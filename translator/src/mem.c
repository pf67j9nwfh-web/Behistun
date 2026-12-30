/* mem.c - the guest's address space: one reservation (ppcx: 4 GB; ppcx64: 256 GB), 4 KB guest pages.

   Pages are numbered by their place in the reservation (goff, ppcx.h): the tables below cover all of it. They are
   zero-filled memory, so a part never used costs nothing.

   The host has 16 KB pages, the guest expects 4 KB ones. A host page is committed (read-write)
   when any of its guest pages is allocated, and decommitted when the last one goes; a guest page
   allocated inside an already committed host page is zeroed, as fresh memory must be. Guest memory
   is never executed natively, so it is read-write, except where the guest protects it (mem_protect). */
#include "ppcx.h"
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/shm.h>

u8 *g_mem;
#define NPAGES (1u << (SPAN_BITS - 12))
#define NHPAGES (1u << (SPAN_BITS - 14))
#define PGA(pg) ((ga_t)(pg) * GPAGE) /* a page's address, as mem.c counts */
static u8 g_used[NPAGES >> 3]; /* one bit per guest 4 KB page */
static size_t g_hpage; /* host page size */
static pthread_mutex_t g_mem_lock = PTHREAD_MUTEX_INITIALIZER;

void mem_fork(int ph) {
    if (ph == 0)
        pthread_mutex_lock(&g_mem_lock);
    else if (ph == 1)
        pthread_mutex_unlock(&g_mem_lock);
    else
        pthread_mutex_init(&g_mem_lock, 0);
}

static int page_used(u32 pg) {
    return (g_used[pg >> 3] >> (pg & 7)) & 1;
}

/* per guest page: 0 read-write (or executable), else 0x80 | PROT_ bits */
static u8 g_gprot[NPAGES];
/* per host page: 1 while a narrower protection is applied to it */
static volatile u8 g_hprot[NHPAGES];
/* per host page: accesses stepped beside a guard page (0xffff: busy, left open) */
static u16 g_hsteps[NHPAGES];
/* host page protection changes and the fault handler's opens and closes, one at a time (a spin lock: the handler
   cannot take a mutex; held only around mprotect calls) */
static volatile char g_hspin;
/* (set once a host page is closed for a guard page beside open ones) */
static volatile int g_guard_closed;

static void hspin_lock(void) {
    while (__atomic_test_and_set(&g_hspin, __ATOMIC_ACQUIRE));
}

static void hspin_unlock(void) {
    __atomic_clear(&g_hspin, __ATOMIC_RELEASE);
}

static void hprot_apply(u32 hp);

static void set_used(u32 pg, int v) {
    if (v)
        g_used[pg >> 3] |= 1 << (pg & 7);
    else
        g_used[pg >> 3] &= ~(1 << (pg & 7));
}

/* Guest memory is at the same host address in every ppcx process (PPCX_MEMBASE), after a page that
   says so ("ppcx mem" and the base). Another process can then work in this one's memory through its
   task port: 10.6 CoreFoundation puts a big pasteboard flavor (8 KB or more) into pboard's memory
   with mach_vm_allocate and mach_vm_write on pboard's task, and the client's data comes back the same
   way. Such requests between ppcx processes are translated (mach.c rtask_msg): the memory goes in
   the target's remote arena, a range of its guest space left unmapped for them (REMOTE_LO..HI). */
#define PPCX_MEMBASE 0x200000000000ull

void mem_init(void) {
    u8 *want = (u8 *)(uintptr_t)(PPCX_MEMBASE - 16384), *p;
    g_hpage = (size_t)getpagesize();
    /* and a guard so a 64-bit access at the top does not leave the reservation (ppcx64: 4 GB, the JIT's check is that
     * coarse) */
    p = mmap(
        want, (1ull << SPAN_BITS) + (WSZ == 8 ? 1ull << 32 : 65536) + 16384, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) {
        perror("ppcx: reserving the guest's address space");
        exit(70);
    }
    g_mem = p + 16384;
    if (p == want && mprotect(p, 16384, PROT_READ | PROT_WRITE) == 0) {
        u64 b = (u64)(uintptr_t)g_mem;
        memcpy(p, "ppcx mem", 8);
        memcpy(p + 8, &b, 8);
        /* the remote arena: used (the allocator leaves it alone), host pages unmapped until another
           process allocates there */
        {
            u32 pg;
            for (pg = REMOTE_LO / GPAGE; pg < REMOTE_HI / GPAGE; pg++) set_used(pg, 1);
        }
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)(g_mem + REMOTE_LO), REMOTE_HI - REMOTE_LO);
    }
}

int mem_remote_arena(ga_t a) {
    return a >= REMOTE_LO && a < REMOTE_HI && (u64)(uintptr_t)g_mem == PPCX_MEMBASE;
}

/* (a 64-bit program's low words: the program itself lies at the bottom, dyld at DYLD64_LO; nothing else may, ppcx.h) */
#ifdef PPCX64
/* PPCX_HIGHTEST=1 (tests): nearly all data goes from HI_LO up, and only where the low word of an address is
   0x60000000-0xb0000000 - which nothing below 4 GB uses then. So an address cut to 32 bits anywhere in ppcx is a
   fault at once, not another block's memory. */
static int high_test(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_HIGHTEST") != 0;
    return v;
}

static int in_reserve(u32 pg, u32 n, u32 *past) {
    if (high_test()) {
        u32 lo = pg & 0xfffff, z = lo >= 0x60000 && lo + n <= 0xb0000;
        if (pg >= HI_LO / GPAGE ? !z && n <= 0x50000 : lo + n > 0x60000 && lo < 0xb0000) {
            *past = pg >= HI_LO / GPAGE && lo < 0x60000 ? pg - lo + 0x60000
                                                        : pg - lo + (pg >= HI_LO / GPAGE ? 0x160000 : 0xb0000);
            return 1;
        }
    }
    if (pg >= HI_LO / GPAGE) return 0;
    if (pg >= 1u << 20) return 0;
    if (pg < g_exe_hi / GPAGE) {
        *past = g_exe_hi / GPAGE;
        return 1;
    }
    if (pg < DYLD64_HI / GPAGE && pg + n > DYLD64_LO / GPAGE) {
        *past = DYLD64_HI / GPAGE;
        return 1;
    }
    return 0;
}
#else
static int in_reserve(u32 pg, u32 n, u32 *past) {
    (void)pg;
    (void)n;
    (void)past;
    return 0;
}
#endif
#define LOWMEM_END (WSZ == 8 ? REMOTE_LO : 0x8fe00000u) /* (32-bit: dyld; 64-bit programs have theirs lower) */

static int range_free(u32 pg0, u32 n) {
    u32 k;
    for (k = 0; k < n; k++)
        if (page_used(pg0 + k)) return 0;
    return 1;
}

/* the first run of n free pages in [pg, limit) starting at a multiple of al: ~0 if none. Whole bytes and
   64-bit words of the bitmap are skipped at once (a big app's heap made the page-by-page scan the cost of
   every vm_allocate: Keynote's font loading spent most of its time here) */
static u32 find_free(u32 pg, u32 limit, u32 n, u32 al) {
    pg = (pg + al - 1) / al * al;
    while (pg + n <= limit) {
        {
            u32 past;
            if (in_reserve(pg, n, &past)) {
                pg = (past + al - 1) / al * al;
                continue;
            }
        }
        if (page_used(pg)) {
            while (pg < limit) {
                if (!(pg & 63) && pg + 64 <= limit) {
                    u64 w;
                    memcpy(&w, &g_used[pg >> 3], 8);
                    if (w == ~0ull) {
                        pg += 64;
                        continue;
                    }
                }
                if (!(pg & 7) && g_used[pg >> 3] == 0xff) {
                    pg += 8;
                    continue;
                }
                if (!page_used(pg)) break;
                pg++;
            }
            pg = (pg + al - 1) / al * al;
            continue;
        }
        {
            u32 r = 0, q = pg;
            while (r < n) {
                if (!(q & 63) && n - r >= 64) {
                    u64 w;
                    memcpy(&w, &g_used[q >> 3], 8);
                    if (!w) {
                        q += 64;
                        r += 64;
                        continue;
                    }
                }
                if (!(q & 7) && n - r >= 8 && !g_used[q >> 3]) {
                    q += 8;
                    r += 8;
                    continue;
                }
                if (page_used(q)) break;
                q++;
                r++;
            }
            if (r >= n) return pg;
            pg = q;
        }
    }
    return ~0u;
}

/* A Mach vm_allocate is rounded up to whole host pages (MEM_ANYWHERE_HPAGE), but the guest gives it back with the
   size it asked for: the rest of the last host page stayed in use for good. coreservicesd allocates and frees
   a 0x1044-byte buffer many times per client, so it kept 16 KB (dirty) each time: 2.2 GB after three days of
   tests, then it stopped answering checkins and every Carbon program hung at launch. The padding of such an
   allocation is remembered here (by the end of what was asked for) and freed with it. */
#define HPX_BUCKETS 1024

static struct {
    ga_t a, req_end, end;
} g_hpx[HPX_BUCKETS][4];

static void hpx_add(ga_t a, ga_t req_end, ga_t end) { /* (g_mem_lock held) */
    int k, b = (int)((req_end / GPAGE) % HPX_BUCKETS);
    static int warned;
    for (k = 0; k < 4; k++)
        if (!g_hpx[b][k].end) {
            g_hpx[b][k].a = a;
            g_hpx[b][k].req_end = req_end;
            g_hpx[b][k].end = end;
            return;
        }
    if (!warned) {
        warned = 1;
        fprintf(
            stderr, "ppcx: vm_allocate padding table bucket full (%08llx): this one's padding stays in use\n", (u64)a);
    }
}

/* the end of the padding of an allocation asked to end at fe (g_mem_lock held) */
static ga_t hpx_pad_end(ga_t addr, ga_t fe) {
    int k, b = (int)((fe / GPAGE) % HPX_BUCKETS);
    for (k = 0; k < 4; k++)
        if (g_hpx[b][k].end && g_hpx[b][k].req_end == fe && g_hpx[b][k].a <= addr) return g_hpx[b][k].end;
    return fe;
}

/* the length to free: up to the padding's end when this free reaches the asked-for end (g_mem_lock held) */
static ga_t hpx_take(ga_t addr, ga_t len) {
    ga_t fe = (ga_t)((((u64)addr + len + GPAGE - 1) / GPAGE) * GPAGE);
    int k, b = (int)((fe / GPAGE) % HPX_BUCKETS);
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_HPXFREE") != 0;
    if (off) return len;
    for (k = 0; k < 4; k++)
        if (g_hpx[b][k].end && g_hpx[b][k].req_end == fe && g_hpx[b][k].a <= addr) {
            ga_t e = g_hpx[b][k].end;
            u32 pg;
            g_hpx[b][k].end = 0;
            /* (the padding is not ours any more) */
            for (pg = (u32)(fe / GPAGE); pg < e / GPAGE; pg++)
                if (!page_used(pg)) return len;
            return e - addr;
        }
    /* entries whose allocation this frees whole (freed some other way): gone */
    {
        u64 fend = (u64)addr + len;
        int j;
        for (b = 0; b < HPX_BUCKETS; b++)
            for (j = 0; j < 4; j++)
                if (g_hpx[b][j].end && g_hpx[b][j].a >= addr && g_hpx[b][j].end <= fend) g_hpx[b][j].end = 0;
    }
    return len;
}

/* (ppcx64) data goes above 4 GB when it is large, or when the low 4 GB are filling up: the libraries a program loads
   later, code it makes, and stacks need room there. Asked for by dyld (it puts libraries' code there): always low. */
#ifdef PPCX64
/* pages of data given out below 4 GB (about: nothing is subtracted for a replaced one) */
static u32 g_lowused;

static ga_t hi_min(void) {
    static ga_t v;
    cpu_t *c = cpu_current();
    if (c && c->pc - DYLD64_LO < DYLD64_HI - DYLD64_LO) return ~0ull;
    /* (PPCX_HIMIN=bytes: what counts as large) */
    if (!v) {
        const char *e = getenv("PPCX_HIMIN");
        v = e ? strtoull(e, 0, 0) : high_test() ? 1 : 64u << 20;
        if (!v) v = 1;
    }
    return g_lowused > 0x60000 ? 1 : v; /* (1.5 GB) */
}

static int find_high(u32 start, u32 n, u32 al, u32 *pg0) {
    u32 pg = ~0u;
    if (start > HI_LO / GPAGE) pg = find_free(start, NPAGES, n, al);
    if (pg == ~0u) pg = find_free(HI_LO / GPAGE, NPAGES, n, al);
    if (pg == ~0u) return 0;
    *pg0 = pg;
    return 1;
}
#else
static ga_t hi_min(void) {
    return ~0u;
}

static int find_high(u32 start, u32 n, u32 al, u32 *pg0) {
    (void)start;
    (void)n;
    (void)al;
    (void)pg0;
    return 0;
}
#endif
/* a place for n pages of data at a multiple of al: from the hint (or the low default) up, below the stack and dyld's
   area; ppcx64: or above 4 GB */
static int find_data(ga_t addr, u32 n, u32 al, u32 *pg0) {
    u32 pg, limit = LOWMEM_END / GPAGE;
    int hi = WSZ == 8 && PGA(n) >= hi_min();
    if (hi && find_high((u32)(addr / GPAGE), n, al, pg0)) return 1;
    if (WSZ == 8 && addr > LOWMEM_END) addr = 0;
    if ((pg = find_free((u32)((addr ? addr : 0x00100000u) / GPAGE), limit, n, al)) != ~0u) {
        *pg0 = pg;
        return 1;
    }
    return WSZ == 8 && !hi && hi_min() != ~(ga_t)0 && find_high(0, n, al, pg0);
}

ga_t mem_alloc(ga_t addr, ga_t len, int fixed) {
    return mem_alloc_al(addr, len, GPAGE, fixed);
}

/* Guest memory of len bytes at a multiple of align. fixed is one of the MEM_ constants (ppcx.h): at addr itself,
   below 2 GB, or anywhere, addr then being where the search starts. Its address, or 0. */
ga_t mem_alloc_al(ga_t addr, ga_t len, ga_t align, int fixed) {
    u32 n, pg0 = 0, k, nreq = 0;
    int found = 0, low = fixed == MEM_LOW;
    if (!len) return 0;
    if (WSZ == 8 && ((u64)len + GPAGE - 1) / GPAGE >= NPAGES) return 0;
    u32 al = (u32)(align / GPAGE);
    n = (u32)(((u64)len + GPAGE - 1) / GPAGE);
    if (low) fixed = MEM_ANYWHERE;
    /* Mach vm_allocate: whole host pages, so that a memory entry made
       of it (mach_make_memory_entry_64 works in host pages) starts at
       the allocation and shares nothing else: ATS hands such a page to
       fontd, which writes the font database generation there */
    if (fixed == MEM_ANYWHERE_HPAGE) {
        u32 per = (u32)(g_hpage / GPAGE);
        if (al < per) al = per;
        nreq = n;
        n = (n + per - 1) / per * per;
        fixed = MEM_ANYWHERE;
    }
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        pg0 = (u32)(goff(addr) / GPAGE);
        if ((u64)pg0 + n > NPAGES) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
        if (fixed == MEM_FIXED_NOREPLACE && !range_free(pg0, n)) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
        found = 1; /* MAP_FIXED replaces what is there */
    } else {
        /* first fit from the hint (or the low default), below the stack and dyld's area */
        u32 start, limit = LOWMEM_END / GPAGE, pg;
        int hi = WSZ == 8 && !low && PGA(n) >= hi_min();
        if (hi && find_high((u32)(addr / GPAGE), n, al, &pg0)) found = 1;
        if (WSZ == 8 && addr > LOWMEM_END) addr = 0;
        start = (u32)((addr ? addr : 0x00100000u) / GPAGE);
        static int high = -1;
        if (high < 0) high = !getenv("PPCX_NO_HIGHMEM");
        if (found)
            ;
        else if ((pg = find_free(start, limit, n, al)) != ~0u) {
            pg0 = pg;
            found = 1;
        }
        /* nothing above the hint: from the bottom */
        else if (addr && (pg = find_free(0x00100000u / GPAGE, limit, n, al)) != ~0u) {
            pg0 = pg;
            found = 1;
        }
        /* then above the main stack, as 10.6's kernel went on searching there: 0xc0000000 up to the commpages
           (0xffdef000). Below 0x8fe00000 alone a program got about 2.2 GB (35 pieces of 64 MB, tests/ppc/memq;
           Rosetta gave 2.9 GB, 47 pieces), and Photoshop and Illustrator size their caches from what they can
           get. 0x8fe00000-0xc0000000 stays out: dyld, the frameworks' text and data, the remote arena and the
           stack. PPCX_NO_HIGHMEM=1: as before. */
        else if (high && (pg = find_free(0xc0000000u / GPAGE, 0xffd00000u / GPAGE, n, al)) != ~0u) {
            pg0 = pg;
            found = 1;
        } else if (WSZ == 8 && !low && !hi && hi_min() != ~(ga_t)0 && find_high(0, n, al, &pg0))
            found = 1;
#ifdef PPCX64
        if (found && pg0 < 1u << 20) g_lowused += n;
#endif
    }
    if (!found) {
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    int reprot = 0;
    /* (new pages are read-write: their host pages opened while they are
       zeroed, the protections of their neighbours put back after) */
    {
        u32 per = (u32)(g_hpage / GPAGE), hp;
        for (k = 0; k < n; k++) g_gprot[pg0 + k] = 0;
        for (hp = pg0 / per; hp < (pg0 + n + per - 1) / per; hp++)
            if (g_hprot[hp]) {
                mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
                g_hprot[hp] = 0;
                reprot = 1;
            }
    }
    { /* host pages with no guest page in use are mapped afresh (zero), in runs: one mmap per run; a new guest
         page in a host page that stayed committed is zeroed (and, under MAP_FIXED, so is a replaced one) */
        u32 per = (u32)(g_hpage / GPAGE), hp, hp0 = pg0 / per, hp1 = (pg0 + n + per - 1) / per, run = 0xffffffffu;
        for (hp = hp0; hp <= hp1; hp++) {
            u32 any = 0;
            if (hp < hp1)
                for (k = 0; k < per; k++)
                    if (page_used(hp * per + k)) {
                        any = 1;
                        break;
                    }
            if (hp < hp1 && !any) {
                if (run == 0xffffffffu) run = hp;
                continue;
            }
            if (run != 0xffffffffu) {
                if (mmap(g_mem + (size_t)run * g_hpage, (size_t)(hp - run) * g_hpage, PROT_READ | PROT_WRITE,
                        MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) {
                    pthread_mutex_unlock(&g_mem_lock);
                    return 0;
                }
                {
                    u32 q;
                    for (q = run; q < hp; q++) g_hprot[q] = 0, g_hsteps[q] = 0;
                }
                run = 0xffffffffu;
            }
            if (hp < hp1)
                for (k = 0; k < per; k++) { /* committed already: zero this allocation's pages in it */
                    u32 pg = hp * per + k;
                    if (pg >= pg0 && pg < pg0 + n) memset(g_mem + (size_t)pg * GPAGE, 0, GPAGE);
                }
        }
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    if (reprot) {
        u32 per = (u32)(g_hpage / GPAGE), hp;
        for (hp = pg0 / per; hp < (pg0 + n + per - 1) / per; hp++) hprot_apply(hp);
    }
    if (nreq && nreq < n) hpx_add(PGA(pg0), PGA(pg0 + nreq), PGA(pg0 + n));
    pthread_mutex_unlock(&g_mem_lock);
    return ga_of(PGA(pg0));
}

/* Mappings of shared objects (files, POSIX shared memory, memory entries) take whole host pages: the guest
   pages past the length asked for belong to the object too. When the guest unmaps such a mapping (its length
   or more, from its start), the whole span goes; before, the padding pages stayed mapped to the object while
   a freed guest page among them was handed out again: Office 2004's ShMem segment (84 bytes) filled with the
   font list, and Word crashed scanning it. */
static struct {
    ga_t a, req, len;
} g_fmap[512];

static void fmap_add(ga_t a, ga_t req, ga_t len) { /* (g_mem_lock held) */
    int k;
    for (k = 0; k < 512; k++)
        if (!g_fmap[k].len) {
            g_fmap[k].a = a;
            g_fmap[k].req = req;
            g_fmap[k].len = len;
            return;
        }
}

void jit_invalidate(u32 a, u32 len);
#ifdef PPCX64
static int g_ncode_twins;
static void code_twin_freed(ga_t a, ga_t len);
#endif
/* Gives up guest memory: the pages are free again, and translated code in them is dropped. */
void mem_free(ga_t addr, ga_t len) {
    ga_t a0 = addr;
    addr = (ga_t)goff(addr);
    if (WSZ == 8 && len >> SPAN_BITS) return;
    {
        int k;
        pthread_mutex_lock(&g_mem_lock);
        len = hpx_take(addr, len);
        for (k = 0; k < 512; k++)
            if (g_fmap[k].len && addr <= g_fmap[k].a && (u64)addr + len >= (u64)g_fmap[k].a + g_fmap[k].req &&
                (u64)addr + len < (u64)g_fmap[k].a + g_fmap[k].len) {
                ga_t e = g_fmap[k].a + g_fmap[k].len;
                len = e - addr;
                g_fmap[k].len = 0;
            } else if (g_fmap[k].len && addr <= g_fmap[k].a && (u64)addr + len >= (u64)g_fmap[k].a + g_fmap[k].len)
                g_fmap[k].len = 0;
        pthread_mutex_unlock(&g_mem_lock);
    }
    if (WSZ == 4 || ga_of(a0) >> 32 == 0) jit_invalidate((u32)a0, (u32)len); /* code there is gone */
    if (mem_remote_arena(addr)) { /* (memory another process put here: unmapped again, for the next) */
        u32 a = (u32)addr & ~(u32)(g_hpage - 1), e = (u32)(((u64)addr + len + g_hpage - 1) & ~(u64)(g_hpage - 1));
        if (e > REMOTE_HI) e = REMOTE_HI;
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)(g_mem + a), e - a);
        return;
    }
    u32 pg0 = (u32)(addr / GPAGE), n = (u32)(((u64)len + GPAGE - 1) / GPAGE), per = (u32)(g_hpage / GPAGE), k, hp;
    if (WSZ == 8 && (u64)pg0 + n > NPAGES) n = NPAGES - pg0;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < n && pg0 + k < NPAGES; k++) {
#ifdef PPCX64
        if (pg0 < 1u << 20 && page_used(pg0 + k) && g_lowused) g_lowused--;
#endif
        set_used(pg0 + k, 0);
        g_gprot[pg0 + k] = 0;
    }
    /* decommitted in runs: one mmap per run */
    {
        u32 hp1 = (pg0 + n + per - 1) / per, run = 0xffffffffu;
        for (hp = pg0 / per; hp <= hp1; hp++) {
            u32 any = 0;
            if (hp < hp1)
                for (k = 0; k < per; k++)
                    if (page_used(hp * per + k)) {
                        any = 1;
                        break;
                    }
            if (hp < hp1 && !any) {
                if (run == 0xffffffffu) run = hp;
                continue;
            }
            if (run != 0xffffffffu) {
                u32 q;
                mmap(g_mem + (size_t)run * g_hpage, (size_t)(hp - run) * g_hpage, PROT_NONE,
                    MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
                for (q = run; q < hp; q++) g_hprot[q] = 0, g_hsteps[q] = 0;
                run = 0xffffffffu;
            }
            if (hp < hp1 && any && g_hprot[hp]) hprot_apply(hp); /* (a page still in use beside freed ones) */
        }
    }
    pthread_mutex_unlock(&g_mem_lock);
#ifdef PPCX64
    if (g_ncode_twins && addr >= HI_LO) code_twin_freed(addr, len);
#endif
}

/* ---- page protections (mprotect, vm_protect) ----
   A guest page that is made read-only or inaccessible, and is not executable, is remembered; a host page (16 KB,
   four guest pages) is given the most permissive protection of its guest pages in use (pages not in use add
   nothing), so an access the guest
   allowed never faults, and one it forbade faults when the whole host page forbids it (a 4 KB guard page inside a
   16 KB host page with other pages open is not enforced). Executable pages are left read-write: ppcx patches and
   watches code. The guest's own access to such a page gets SIGBUS with KERN_PROTECTION_FAILURE, as on 10.6 (cpu.c);
   ppcx's access (a system call writing into a buffer, a hook, another thread) opens that host page again instead
   of failing - the kernel would have said EFAULT. PPCX_NO_MPROTECT=1: protections ignored, as before. */
int mem_prot_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_MPROTECT");
    return on;
}

static void hprot_apply(u32 hp) { /* (g_mem_lock held) */
    u32 per = (u32)(g_hpage / GPAGE), k;
    int eff = 0, none = 0;
    for (k = 0; k < per; k++) {
        u32 pg = hp * per + k;
        eff |= !page_used(pg) ? 0 : !g_gprot[pg] ? 3 : (g_gprot[pg] & 3); /* (a page not in use gives no access) */
        if (page_used(pg) && g_gprot[pg] && !(g_gprot[pg] & 3)) none = 1;
    }
    /* a guard page (no access) closes its whole host page; its neighbours' accesses are done one instruction at a
       time (mem_prot_fault 3). Read-only pages beside read-write ones leave the host page read-write. */
    {
        static int off = -1;
        if (off < 0) {
            const char *e = getenv("PPCX_GUARDSTEP");
            /* (PPCX_NO_GUARDSTEP=1: guard pages beside open
               pages in one host page not enforced) */
            off = e ? !atoi(e) : getenv("PPCX_NO_GUARDSTEP") ? 1 : !strstr(g_exe_path, "/JavaVM.framework/");
        }
        if (none && g_hsteps[hp] != 0xffff && !off) {
            if (eff) g_guard_closed = 1;
            eff = 0;
        }
    }
    if (eff & PROT_WRITE) eff = PROT_READ | PROT_WRITE; /* (write-only: read-write) */
    hspin_lock();
    if (eff == (PROT_READ | PROT_WRITE)) {
        if (g_hprot[hp]) {
            mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
            g_hprot[hp] = 0;
        }
        hspin_unlock();
        return;
    }
    if (!mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, eff)) g_hprot[hp] = 1;
    hspin_unlock();
}
#ifdef PPCX64
/* Code that a program makes above 4 GB (Core Data's accessors, closures: data memory, then made executable): a code
   address is known by its low word everywhere here, so such pages get a second place below 4 GB, the same memory
   (mach_vm_remap), and a branch to them goes there (cpu.c pz_fault). */
static int mem_any_used(u32 pg, u32 n) {
    u32 k;
    for (k = 0; k < n; k++)
        if (page_used(pg + k)) return 1;
    return 0;
}

/* host pages from hp, n of them; the first one's second place */
static struct {
    u32 hp, n, lo;
} g_code_twins[1024];

static int g_ncode_twins;
static pthread_mutex_t g_code_twins_lock = PTHREAD_MUTEX_INITIALIZER;

/* the second place of code at a: 0 if it has none */
static u32 mem_code_low(ga_t a) {
    u32 hp = (u32)(goff(a) / g_hpage), r = 0;
    int k;
    if (a < HI_LO || !g_ncode_twins) return 0;
    pthread_mutex_lock(&g_code_twins_lock);
    for (k = 0; k < g_ncode_twins && !r; k++)
        if (hp - g_code_twins[k].hp < g_code_twins[k].n)
            r = (g_code_twins[k].lo + (hp - g_code_twins[k].hp)) * (u32)g_hpage + (u32)(a & (g_hpage - 1));
    pthread_mutex_unlock(&g_code_twins_lock);
    return r;
}

/* the code at [a, a+len) has changed, or may have */
void mem_code_changed(ga_t a, ga_t len) {
    ga_t e = a + len, n;
    if (!(a >> 32)) {
        jit_invalidate((u32)a, (u32)len);
        return;
    }
    if (g_ncode_twins)
        for (; a < e; a += n) {
            u32 lo = mem_code_low(a);
            n = g_hpage - (a & (g_hpage - 1));
            if (n > e - a) n = e - a;
            if (lo) jit_invalidate(lo, (u32)n);
        }
}

void mem_code_high(ga_t a, ga_t len) { /* [a, a+len) is executable now */
    u32 hp = (u32)(a / g_hpage), e = (u32)((a + len + g_hpage - 1) / g_hpage), q;
    if (a < HI_LO || !len || len > 1u << 30) return;
    mem_code_changed(a, len);
    while (hp < e) {
        vm_prot_t cur, mx;
        mach_vm_address_t h;
        ga_t lo;
        size_t sz;
        if (mem_code_low((ga_t)hp * g_hpage)) {
            hp++;
            continue;
        }
        for (q = hp + 1; q < e && !mem_code_low((ga_t)q * g_hpage); q++);
        sz = (size_t)(q - hp) * g_hpage;
        if (g_ncode_twins >= 1024 || !(lo = mem_alloc_al(0, sz, g_hpage, MEM_LOW))) {
            fprintf(stderr, "ppcx: no room below 4 GB for %zu KB of code at %08llx\n", sz >> 10, (u64)hp * g_hpage);
            return;
        }
        h = (mach_vm_address_t)(uintptr_t)(g_mem + lo);
        if (mach_vm_remap(mach_task_self(), &h, sz, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)hp * g_hpage), 0, &cur, &mx, VM_INHERIT_COPY) ||
            mprotect(g_mem + lo, sz, PROT_READ | PROT_WRITE)) {
            mem_free(lo, sz);
            return;
        }
        pthread_mutex_lock(&g_code_twins_lock);
        g_code_twins[g_ncode_twins].hp = hp;
        g_code_twins[g_ncode_twins].n = q - hp;
        g_code_twins[g_ncode_twins].lo = (u32)(lo / g_hpage);
        g_ncode_twins++;
        pthread_mutex_unlock(&g_code_twins_lock);
        TR(1, "[mem] code at %08llx (%zu KB): also at %08llx\n", (u64)hp * g_hpage, sz >> 10, (u64)lo);
        hp = q;
    }
}

/* a branch to a, above 4 GB: its place below. Memory that was never made executable too (libffi's closures lie in
   malloc's): then the megabyte around it, as far as it is in use, so that code does not run out of it */
u32 mem_code_enter(ga_t a) {
    u32 lo = mem_code_low(a), per = (u32)(g_hpage / GPAGE), mb = (1u << 20) / (u32)g_hpage, h, b, e;
    ga_t g = (ga_t)goff(a);
    if (lo || a < HI_LO || !mem_mapped(a, 4)) return lo;
    h = (u32)(g / g_hpage);
#define XA_USED(p) mem_any_used((p) * per, per)
    for (b = h; b % mb && XA_USED(b - 1); b--);
    for (e = h + 1; e % mb && XA_USED(e); e++);
    mem_code_high((ga_t)b * g_hpage, (ga_t)(e - b) * g_hpage);
    return mem_code_low(a);
}

/* (after a free: a host page of code with nothing in use loses its second place; the others keep theirs) */
static void code_twin_freed(ga_t a, ga_t len) {
    int k;
    u32 per = (u32)(g_hpage / GPAGE), h0 = (u32)(a / g_hpage), h1 = (u32)((a + len) / g_hpage), h, z;
    for (k = 0; k < g_ncode_twins; k++) {
        u32 lo = 0;
        pthread_mutex_lock(&g_code_twins_lock);
        if (k < g_ncode_twins)
            for (h = g_code_twins[k].hp > h0 ? g_code_twins[k].hp : h0, z = g_code_twins[k].hp + g_code_twins[k].n;
                h < z && h <= h1; h++) {
                u32 i = h - g_code_twins[k].hp;
                if (mem_any_used(h * per, per)) continue;
                if (h + 1 < z && i && g_ncode_twins >= 1024) continue; /* (no room to split) */
                lo = g_code_twins[k].lo + i;
                if (h + 1 < z && i) {
                    g_code_twins[g_ncode_twins].hp = h + 1;
                    g_code_twins[g_ncode_twins].n = z - h - 1;
                    g_code_twins[g_ncode_twins].lo = lo + 1;
                    g_ncode_twins++;
                } else if (h + 1 < z) {
                    g_code_twins[k].hp++;
                    g_code_twins[k].lo++;
                    g_code_twins[k].n--;
                    k--;
                    break;
                }
                g_code_twins[k].n = i;
                if (!i) g_code_twins[k] = g_code_twins[--g_ncode_twins];
                k--;
                break;
            }
        pthread_mutex_unlock(&g_code_twins_lock);
        if (lo) mem_free((ga_t)lo * g_hpage, g_hpage);
    }
}
#else
u32 mem_code_enter(ga_t a) {
    (void)a;
    return 0;
}

void mem_code_changed(ga_t a, ga_t len) {
    jit_invalidate(a, len);
}

void mem_code_high(ga_t a, ga_t len) {
    (void)a;
    (void)len;
}
#endif
static int mem_protect1(ga_t addr, ga_t len, int prot);

int mem_protect(ga_t addr, ga_t len, int prot) {
    int r = mem_protect1(addr, len, prot);
    if (WSZ == 8 && !r && (prot & PROT_EXEC) && addr >> 32) mem_code_high((ga_t)goff(addr), len);
    return r;
}

/* mprotect on guest pages (4 KB): this Mac's pages of 16 KB get the most that any guest page in them needs. */
static int mem_protect1(ga_t addr, ga_t len, int prot) {
    if (WSZ == 8 && len >> SPAN_BITS) return -1;
    u32 pg0 = (u32)(goff(addr) / GPAGE), n = (u32)(((u64)(addr % GPAGE) + len + GPAGE - 1) / GPAGE),
        per = (u32)(g_hpage / GPAGE), k, hp;
    /* (PPCX_MPLOG=1: each call logged) */
    {
        static int lg = -1;
        if (lg < 0) lg = getenv("PPCX_MPLOG") != 0;
        if (lg)
            fprintf(stderr, "[mprotect] %08llx +%llx prot %d%s\n", (u64)addr, (u64)len, prot,
                mem_remote_arena(addr) ? " (remote arena)" : "");
    }
    if (!mem_prot_on() || !len) return 0;
    if ((u64)pg0 + n > NPAGES) return -1;
    pthread_mutex_lock(&g_mem_lock);
    /* (ENOMEM) */
    for (k = 0; k < n; k++)
        if (!page_used(pg0 + k)) {
            pthread_mutex_unlock(&g_mem_lock);
            return -1;
        }
    /* (a vm_allocate's or mmap's padding to the host page's end:
       protected as its last page) */
    {
        u32 pe = (u32)(hpx_pad_end((ga_t)goff(addr), PGA(pg0 + n)) / GPAGE);
        if (pe > pg0 + n && pe - (pg0 + n) < per) n = pe - pg0;
    }
    for (k = 0; k < n; k++) g_gprot[pg0 + k] = (prot & PROT_EXEC) || (prot & PROT_WRITE) ? 0 : (u8)(0x80 | (prot & 7));
    for (hp = pg0 / per; hp < (pg0 + n + per - 1) / per; hp++) hprot_apply(hp);
    pthread_mutex_unlock(&g_mem_lock);
    return 0;
}

/* a host fault at guest address ga: 0 not ours; 1 a protection the guest set (its own access: its signal);
   2 opened again for ppcx's access (retry); 3 the guest's access to a page that allows it, in a host page closed
   for a neighbour (a 4 KB guard page): the access is done in the fault handler with the host page opened for it
   (cpu.c emu_ldst); 4 a page not in use beside protected ones (KERN_INVALID_ADDRESS); 5 a page in use whose host
   page allows the access by now (another thread opened it after the fault): the caller tries again, a few times */
int mem_prot_fault(ga_t *pga, int guest_access, int is_write) {
    ga_t ga = (ga_t)goff(*pga);
    u32 hp = (u32)(ga / g_hpage), pg = (u32)(ga / GPAGE);
    u8 p;
    if (hp >= NHPAGES) return 0;
    /* (this Mac reports a wide access - a block copy, a vector - by its start: one that begins in an open host page
       and runs into a closed one is that one's) */
    if (!g_hprot[hp] && (u64)ga + 256 >= (u64)(hp + 1) * g_hpage && hp + 1 < NHPAGES && g_hprot[hp + 1]) {
        hp++;
        ga = (ga_t)hp * (u32)g_hpage;
        pg = (u32)(ga / GPAGE);
        *pga = ga;
    }
    if (!g_hprot[hp]) {
        /* (not marked: a fault of its own - unmapped, a file's end - unless a page in use sits in a host page that
           this Mac has closed: an open by another thread crossed a close (hprot_apply) - then it is ours) */
        mach_vm_address_t ra = (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)hp * g_hpage);
        mach_vm_size_t rs = 0;
        vm_region_basic_info_data_64_t bi;
        mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t on = MACH_PORT_NULL;
        if (!page_used(pg) || mem_remote_arena(ga)) return 0;
        if (mach_vm_region(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &on) !=
                KERN_SUCCESS ||
            ra > (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)hp * g_hpage))
            return 0;
        /* (open by now: another thread opened it) */
        if (bi.protection & (is_write ? VM_PROT_WRITE : VM_PROT_READ)) return 5;
        if (getenv("PPCX_MPLOG2"))
            fprintf(stderr, "[mprotect] fault %08llx: host page closed but not marked (a race): reopened\n", (u64)ga);
        hspin_lock();
        g_hprot[hp] = 1;
        hspin_unlock();
    }
    if (!guest_access) {
        hspin_lock();
        mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
        g_hprot[hp] = 0;
        hspin_unlock();
        return 2;
    }
    if (!page_used(pg)) {
        if (getenv("PPCX_MPLOG")) {
            u32 k, per = (u32)(g_hpage / GPAGE);
            fprintf(stderr, "[mprotect] fault at %08llx: page not in use; its host page:", (u64)ga);
            for (k = 0; k < per; k++) fprintf(stderr, " %d/%02x", page_used(hp * per + k), g_gprot[hp * per + k]);
            fprintf(stderr, "\n");
        }
        return 4;
    }
    p = g_gprot[pg];
    if (!p || (!is_write && (p & PROT_READ))) {
        /* (a busy page beside the guard: left open, the guard not enforced) */
        if (++g_hsteps[hp] >= 4096) {
            g_hsteps[hp] = 0xffff;
            hspin_lock();
            mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
            g_hprot[hp] = 0;
            hspin_unlock();
            if (getenv("PPCX_MPLOG"))
                fprintf(stderr, "[mprotect] host page %08llx: its open pages are busy; left open\n", (u64)hp * g_hpage);
            return 2;
        }
        return 3;
    }
    return 1;
}

/* host pages closed only for a guard page beside open guest pages (sys.c: a BSD call's EFAULT) */
int mem_guard_any(void) {
    return g_guard_closed;
}

/* Opens the host pages that are closed only because a guard page lies in them (above); how many. */
int mem_guard_open_all(void) {
    u32 hp, per = (u32)(g_hpage / GPAGE), k;
    int n = 0;
    for (hp = 0; hp < NHPAGES; hp++) {
        int none = 0, open = 0;
        if (WSZ == 8 && !(hp & 7)) {
            u64 w;
            memcpy(&w, (const void *)&g_hprot[hp], 8);
            if (!w) {
                hp += 7;
                continue;
            }
        }
        if (!g_hprot[hp] || g_hsteps[hp] == 0xffff) continue;
        for (k = 0; k < per; k++) {
            u32 pg = hp * per + k;
            if (!page_used(pg)) continue;
            if (!g_gprot[pg] || (g_gprot[pg] & 3))
                open = 1;
            else
                none = 1;
        }
        if (!none || !open) continue;
        g_hsteps[hp] = 0xffff;
        hspin_lock();
        mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
        g_hprot[hp] = 0;
        hspin_unlock();
        n++;
    }
    return n;
}

int mem_prot_open(ga_t ga) { /* (an allowed access that cannot be stepped: the host page opened) */
    u32 hp = (u32)(goff(ga) / g_hpage);
    hspin_lock();
    mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
    g_hprot[hp] = 0;
    hspin_unlock();
    return 2;
}

/* (cpu.c emu_ldst, in the fault handler: no lock; the host pages of [h, h+n) opened, then given the protection
   hprot_apply would) */
static int hprot_eff(u32 hp) {
    u32 per = (u32)(g_hpage / GPAGE), k;
    int eff = 0, none = 0;
    for (k = 0; k < per; k++) {
        u32 pg = hp * per + k;
        if (!page_used(pg)) continue;
        eff |= !g_gprot[pg] ? 3 : (g_gprot[pg] & 3);
        if (g_gprot[pg] && !(g_gprot[pg] & 3)) none = 1;
    }
    if (eff & PROT_WRITE) eff = PROT_READ | PROT_WRITE;
    if (none && g_hsteps[hp] != 0xffff) eff = 0; /* (only reached when hprot_apply closed it) */
    return eff;
}

int mem_emu_allowed(ga_t a, u32 n, int wr, ga_t *bad) { /* (every guest page the access touches allows it) */
    a = (ga_t)goff(a);
    u32 pg = (u32)(a / GPAGE), last = (u32)(((u64)a + n - 1) / GPAGE);
    for (; pg <= last; pg++) {
        u8 p = g_gprot[pg];
        if (!page_used(pg) || (p && (wr || !(p & PROT_READ)))) {
            *bad = PGA(pg) > a ? PGA(pg) : a;
            return 0;
        }
    }
    return 1;
}

void mem_emu_open(u8 *h, size_t n) { /* (takes the spin lock; mem_emu_close gives it back) */
    ga_t a = (ga_t)(h - g_mem);
    u32 hp = (u32)(a / g_hpage), he = (u32)(((u64)a + n - 1) / g_hpage);
    hspin_lock();
    for (; hp <= he; hp++)
        if (g_hprot[hp]) mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
}

void mem_emu_close(u8 *h, size_t n) {
    ga_t a = (ga_t)(h - g_mem);
    u32 hp = (u32)(a / g_hpage), he = (u32)(((u64)a + n - 1) / g_hpage);
    for (; hp <= he; hp++)
        if (g_hprot[hp]) {
            int eff = hprot_eff(hp);
            if (eff != (PROT_READ | PROT_WRITE)) mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, eff);
        }
    hspin_unlock();
}

int mem_mapped(ga_t addr, ga_t len) {
    if (WSZ == 8 && len >> SPAN_BITS) return 0;
    addr = (ga_t)goff(addr);
    u64 end = (u64)addr + (len ? len : 1);
    if (end > 1ull << SPAN_BITS) return 0;
    u32 pg = (u32)(addr / GPAGE), last = (u32)((end - 1) / GPAGE);
    for (; pg <= last; pg++)
        if (!page_used(pg)) return 0;
    return 1;
}

/* Did the guest leave all of this writable? (mapped memory: mem_mapped) */
int mem_writable(ga_t addr, ga_t len) {
    u64 pg = goff(addr) / GPAGE, last = (goff(addr) + (len ? len : 1) - 1) / GPAGE;
    for (; pg <= last; pg++)
        if (g_gprot[pg] && !(g_gprot[pg] & PROT_WRITE)) return 0;
    return 1;
}

u32 mem_strlen(ga_t a) {
    return (u32)strlen((char *)GPTR(a));
}

void mem_copyin(void *dst, ga_t a, size_t n) {
    memcpy(dst, GPTR(a), n);
}

void mem_copyout(ga_t a, const void *src, size_t n) {
    memcpy(GPTR(a), src, n);
}

/* the allocated run of pages at or above addr: 0 if none */
#ifdef PPCX64
static int region_in(u32 pg, u32 limit, u32 *a, u32 *b) { /* (g_mem_lock held) */
    u32 e;
    while (pg < limit && !page_used(pg)) {
        if (!(pg & 63)) {
            u64 w;
            memcpy(&w, &g_used[pg >> 3], 8);
            if (!w) {
                pg += 64;
                continue;
            }
        }
        pg++;
    }
    if (pg >= limit) return 0;
    for (e = pg; e < limit && page_used(e);) {
        if (!(e & 63) && e + 64 <= limit) {
            u64 w;
            memcpy(&w, &g_used[e >> 3], 8);
            if (w == ~0ull) {
                e += 64;
                continue;
            }
        }
        e++;
    }
    *a = pg;
    *b = e;
    return 1;
}

/* (in the order of the addresses the program sees: low memory without dyld's part, the program, the high data, dyld,
 * the top) */
int mem_region(ga_t addr, ga_t *start, ga_t *len) {
    /* the address it begins at, its pages */
    static const struct {
        u64 at;
        u32 lo, hi;
    } part[] = {{0, 0, DYLD64_LO / GPAGE}, {DYLD64_HI, DYLD64_HI / GPAGE, TOP64_LO / GPAGE},
        {0x100000000ull, 1u << 20, NPAGES}, {0x7fff00000000ull | DYLD64_LO, DYLD64_LO / GPAGE, DYLD64_HI / GPAGE},
        {0xffffffff00000000ull | TOP64_LO, TOP64_LO / GPAGE, 1u << 20}};

    /* (whole: as the program sees it) */
    u32 a, b;
    int k, ok = 0;
    u64 w = addr;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < 5 && !ok; k++) {
        u64 size = (u64)(part[k].hi - part[k].lo) * GPAGE;
        if (w >= part[k].at && w - part[k].at >= size) continue;
        ok = region_in(part[k].lo + (w > part[k].at ? (u32)((w - part[k].at) / GPAGE) : 0), part[k].hi, &a, &b);
    }
    pthread_mutex_unlock(&g_mem_lock);
    if (!ok) return 0;
    *start = ga_of(PGA(a));
    *len = PGA(b - a);
    return 1;
}
#else
int mem_region(ga_t addr, ga_t *start, ga_t *len) {
    u32 pg = addr / GPAGE, e;
    pthread_mutex_lock(&g_mem_lock);
    while (pg < (1u << 20) && !page_used(pg)) pg++;
    if (pg >= (1u << 20)) {
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    for (e = pg; e < (1u << 20) && page_used(e); e++);
    pthread_mutex_unlock(&g_mem_lock);
    *start = pg * GPAGE;
    *len = (e - pg) * GPAGE;
    return 1;
}
#endif

/* Whole host pages about to be replaced by a mapping at a fixed place: what the guest's mprotect set for the old ones
   does not hold for the new. (g_mem_lock held) */
static void forget_protection(u32 pg0, u32 n) {
    u32 per = (u32)(g_hpage / GPAGE), hp;
    memset(g_gprot + pg0, 0, n);
    for (hp = pg0 / per; hp < (pg0 + n) / per; hp++) g_hprot[hp] = 0, g_hsteps[hp] = 0;
}

/* map a host memory object (a named entry another process or we made) into guest memory: shared,
   as vm_map does. The host maps whole 16 KB pages, so the guest address must be host-page aligned;
   an anywhere request gets such an address. Returns the guest address, 0 on failure. */

ga_t mem_map_object(u32 obj, ga_t addr, ga_t len, u64 off, int fixed) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    mach_vm_address_t ha;
    kern_return_t kr;
    if (!len) return 0;
    ga_t req = len;
    if (WSZ == 8 && len >= 1ull << SPAN_BITS) return 0;
    len = (ga_t)(((u64)len + g_hpage - 1) & ~(u64)(g_hpage - 1));
    n = (u32)(len / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        if (addr % g_hpage) {
            pthread_mutex_unlock(&g_mem_lock);
            TR(1, "[mem] vm_map of an object at %08llx: not host-page aligned\n", (u64)addr);
            return 0;
        }
        pg0 = (u32)(goff(addr) / GPAGE);
        if ((u64)pg0 + n > NPAGES) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
        if (fixed == MEM_FIXED_NOREPLACE && !range_free(pg0, n)) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
    } else {
        if (!find_data(addr, n, per, &pg0)) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
    }
    if (fixed) forget_protection(pg0, n);
    ha = (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)pg0 * GPAGE);
    kr = mach_vm_map(mach_task_self(), &ha, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, obj, off, FALSE,
        VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_COPY);
    /* a memory entry made read-write (not executable) refuses a mapping whose maximum is more (KERN_INVALID_RIGHT):
       fontd mapping the page an ATS client shares with it. Then read-write, then read-only. */
    if (kr == KERN_INVALID_RIGHT || kr == KERN_PROTECTION_FAILURE)
        kr = mach_vm_map(mach_task_self(), &ha, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, obj, off, FALSE,
            VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY);
    if (kr == KERN_INVALID_RIGHT || kr == KERN_PROTECTION_FAILURE)
        kr = mach_vm_map(mach_task_self(), &ha, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, obj, off, FALSE,
            VM_PROT_READ, VM_PROT_READ, VM_INHERIT_COPY);
    if (kr == KERN_INVALID_ARGUMENT && req < len) {
        /* an entry smaller than a host page (an ATS client shares 4 KB with fontd): its own size;
           the kernel maps the host page it lies in (the guest address keeps the entry's offset in it) */
        mach_vm_address_t h2 = ha;
        kr = mach_vm_map(mach_task_self(), &h2, req, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | VM_FLAGS_RETURN_DATA_ADDR,
            obj, off, FALSE, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY);
        TR(1, "[mem] mach_vm_map of object %#x, %#llx bytes (smaller than a host page) -> %#x at +%#llx\n", obj,
            (u64)req, kr, (unsigned long long)(h2 - ha));
        if (!kr && h2 != ha) {
            u32 d = (u32)(h2 - ha);
            for (k = 0; k < n; k++) set_used(pg0 + k, 1);
            fmap_add(PGA(pg0), d + req, PGA(n));
            pthread_mutex_unlock(&g_mem_lock);
            return ga_of(PGA(pg0)) + d;
        }
    }
    if (kr) {
        mach_port_type_t t = 0;
        kern_return_t k2 = mach_port_type(mach_task_self(), obj, &t);
        pthread_mutex_unlock(&g_mem_lock);
        TR(1, "[mem] mach_vm_map of object %#x (type %#x/%#x) len %#llx off %#llx: %#x\n", obj, t, k2, (u64)len,
            (unsigned long long)off, kr);
        return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    fmap_add(PGA(pg0), req, PGA(n));
    pthread_mutex_unlock(&g_mem_lock);
    return ga_of(PGA(pg0));
}

/* host memory (page-aligned, ours: a received message's out-of-line data) moved into guest memory without
   copying: remapped at a host-page-aligned guest address. The host mapping at src is gone afterwards (as
   vm_deallocate would leave it). Returns the guest address, 0 on failure (the caller copies instead). */
ga_t mem_take_host(void *src, ga_t len) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    mach_vm_address_t ha;
    vm_prot_t cur, max;
    kern_return_t kr;
    size_t rl;
    if (!len || ((uintptr_t)src & (g_hpage - 1))) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1);
    n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if (!find_data(0, n, per, &pg0)) {
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    ha = (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)pg0 * GPAGE);
    kr = mach_vm_remap(mach_task_self(), &ha, rl, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
        (mach_vm_address_t)(uintptr_t)src, FALSE, &cur, &max, VM_INHERIT_COPY);
    if (kr) {
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    mach_vm_protect(mach_task_self(), ha, rl, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    pthread_mutex_unlock(&g_mem_lock);
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)src, rl);
    return ga_of(PGA(pg0));
}

/* SysV shared memory (shmat): the host's segment attached in the guest's space, at host-page alignment.
   Returns the guest address, 0 on failure. mem_unmap_shm: shmdt and the range given back. */

static struct {
    ga_t a, len;
} g_shm_maps[64];

/* Attaches the System V shared memory id to guest memory, len bytes; the address, or 0. */
ga_t mem_map_shm(int id, ga_t len, int rdonly) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    size_t rl;
    void *h, *r;
    if (!len) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1);
    n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if (!find_data(0, n, per, &pg0)) {
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    h = g_mem + (size_t)pg0 * GPAGE;
    munmap(h, rl);
    r = shmat(id, h, rdonly ? SHM_RDONLY : 0);
    if (r != h) {
        if (r != (void *)-1) shmdt(r);
        mmap(h, rl, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    for (k = 0; k < 64; k++)
        if (!g_shm_maps[k].len) {
            g_shm_maps[k].a = ga_of(PGA(pg0));
            g_shm_maps[k].len = (ga_t)rl;
            break;
        }
    pthread_mutex_unlock(&g_mem_lock);
    return ga_of(PGA(pg0));
}

int mem_unmap_shm(ga_t a) {
    int k;
    ga_t len = 0;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < 64; k++)
        if (g_shm_maps[k].len && g_shm_maps[k].a == a) {
            len = g_shm_maps[k].len;
            g_shm_maps[k].len = 0;
            break;
        }
    pthread_mutex_unlock(&g_mem_lock);
    if (!len) {
        errno = EINVAL;
        return -1;
    }
    if (shmdt(g_mem + a)) return -1;
    mmap(g_mem + a, len, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
    mem_free(a, len);
    return 0;
}

/* a shared mapping of a file descriptor (POSIX shared memory: securityd's notification segment, ColorSync's
   profile cache) at a host-page-aligned guest address. Returns the guest address, 0 on failure. fd -1: shared
   anonymous memory (MAP_SHARED|MAP_ANON, seen by a forked child). */
ga_t mem_map_fd(ga_t addr, ga_t len, int prot, int fd, s64 off, int fixed) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    size_t rl;
    if (!len || (off & (s64)(g_hpage - 1))) return 0;
    if (WSZ == 8 && len >= 1ull << SPAN_BITS) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1);
    n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        if (addr % g_hpage) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
        pg0 = (u32)(goff(addr) / GPAGE);
        if (WSZ == 8 && (u64)pg0 + n > NPAGES) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
    } else {
        if (!find_data(addr, n, per, &pg0)) {
            pthread_mutex_unlock(&g_mem_lock);
            return 0;
        }
    }
    if (fixed) forget_protection(pg0, n);
    if (mmap(g_mem + (size_t)pg0 * GPAGE, rl, (prot & 3) ? (prot & 3) : PROT_READ,
            (prot & MEM_MAP_PRIVATE ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED | (fd < 0 ? MAP_ANON : 0), fd,
            off) == MAP_FAILED) {
        mmap(g_mem + (size_t)pg0 * GPAGE, rl, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
        pthread_mutex_unlock(&g_mem_lock);
        return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    fmap_add(PGA(pg0), len, PGA(n));
    pthread_mutex_unlock(&g_mem_lock);
    return ga_of(PGA(pg0));
}
