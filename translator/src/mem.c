/* mem.c - the guest's 32-bit address space: one 4 GB reservation, 4 KB guest pages.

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

u8 *g_mem;
static u8 g_used[1u << 20 >> 3];                   /* one bit per guest 4 KB page */
static size_t g_hpage;                              /* host page size */
static pthread_mutex_t g_mem_lock = PTHREAD_MUTEX_INITIALIZER;
void mem_fork(int ph) { if (ph == 0) pthread_mutex_lock(&g_mem_lock); else if (ph == 1) pthread_mutex_unlock(&g_mem_lock); else pthread_mutex_init(&g_mem_lock, 0); }

static int page_used(u32 pg) { return (g_used[pg >> 3] >> (pg & 7)) & 1; }
static u8 g_gprot[1u << 20];                       /* per guest page: 0 read-write (or executable), else 0x80 | PROT_ bits */
static volatile u8 g_hprot[1u << 18];
static u16 g_hsteps[1u<<18];                       /* per host page: accesses stepped beside a guard page (0xffff: busy, left open) */               /* per host page: 1 while a narrower protection is applied to it */
/* host page protection changes and the fault handler's opens and closes, one at a time (a spin lock: the handler
   cannot take a mutex; held only around mprotect calls) */
static volatile char g_hspin;
static volatile int g_guard_closed;                /* (set once a host page is closed for a guard page beside open ones) */
static void hspin_lock(void) { while (__atomic_test_and_set(&g_hspin, __ATOMIC_ACQUIRE)) ; }
static void hspin_unlock(void) { __atomic_clear(&g_hspin, __ATOMIC_RELEASE); }
static void hprot_apply(u32 hp);
static void set_used(u32 pg, int v) { if (v) g_used[pg >> 3] |= 1 << (pg & 7); else g_used[pg >> 3] &= ~(1 << (pg & 7)); }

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
    /* 4 GB plus a guard so a 64-bit access at the top does not leave the reservation */
    p = mmap(want, (1ull << 32) + 65536 + 16384, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { perror("ppcx: reserving 4 GB"); exit(70); }
    g_mem = p + 16384;
    if (p == want && mprotect(p, 16384, PROT_READ | PROT_WRITE) == 0) {
        u64 b = (u64)(uintptr_t)g_mem; memcpy(p, "ppcx mem", 8); memcpy(p + 8, &b, 8);
        /* the remote arena: used (the allocator leaves it alone), host pages unmapped until another
           process allocates there */
        {   u32 pg; for (pg = REMOTE_LO / GPAGE; pg < REMOTE_HI / GPAGE; pg++) set_used(pg, 1); }
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)(g_mem + REMOTE_LO), REMOTE_HI - REMOTE_LO);
    }
}
int mem_remote_arena(u32 a) { return a >= REMOTE_LO && a < REMOTE_HI && (u64)(uintptr_t)g_mem == PPCX_MEMBASE; }

static int range_free(u32 pg0, u32 n) {
    u32 k;
    for (k = 0; k < n; k++) if (page_used(pg0 + k)) return 0;
    return 1;
}

/* the first run of n free pages in [pg, limit) starting at a multiple of al: ~0 if none. Whole bytes and
   64-bit words of the bitmap are skipped at once (a big app's heap made the page-by-page scan the cost of
   every vm_allocate: Keynote's font loading spent most of its time here) */
static u32 find_free(u32 pg, u32 limit, u32 n, u32 al) {
    pg = (pg + al - 1) / al * al;
    while (pg + n <= limit) {
        if (page_used(pg)) {
            while (pg < limit) {
                if (!(pg & 63) && pg + 64 <= limit) { u64 w; memcpy(&w, &g_used[pg >> 3], 8); if (w == ~0ull) { pg += 64; continue; } }
                if (!(pg & 7) && g_used[pg >> 3] == 0xff) { pg += 8; continue; }
                if (!page_used(pg)) break;
                pg++;
            }
            pg = (pg + al - 1) / al * al;
            continue;
        }
        {   u32 r = 0, q = pg;
            while (r < n) {
                if (!(q & 63) && n - r >= 64) { u64 w; memcpy(&w, &g_used[q >> 3], 8); if (!w) { q += 64; r += 64; continue; } }
                if (!(q & 7) && n - r >= 8 && !g_used[q >> 3]) { q += 8; r += 8; continue; }
                if (page_used(q)) break;
                q++; r++;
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
static struct { u32 a, req_end, end; } g_hpx[HPX_BUCKETS][4];
static void hpx_add(u32 a, u32 req_end, u32 end) {   /* (g_mem_lock held) */
    int k, b = (int)((req_end / GPAGE) % HPX_BUCKETS);
    static int warned;
    for (k = 0; k < 4; k++) if (!g_hpx[b][k].end) { g_hpx[b][k].a = a; g_hpx[b][k].req_end = req_end; g_hpx[b][k].end = end; return; }
    if (!warned) { warned = 1; fprintf(stderr, "ppcx: vm_allocate padding table bucket full (%08x): this one's padding stays in use\n", a); }
}
static u32 hpx_pad_end(u32 addr, u32 fe) {          /* the end of the padding of an allocation asked to end at fe (g_mem_lock held) */
    int k, b = (int)((fe / GPAGE) % HPX_BUCKETS);
    for (k = 0; k < 4; k++) if (g_hpx[b][k].end && g_hpx[b][k].req_end == fe && g_hpx[b][k].a <= addr) return g_hpx[b][k].end;
    return fe;
}
static u32 hpx_take(u32 addr, u32 len) {           /* the length to free: up to the padding's end when this free reaches the asked-for end (g_mem_lock held) */
    u32 fe = (u32)((((u64)addr + len + GPAGE - 1) / GPAGE) * GPAGE);
    int k, b = (int)((fe / GPAGE) % HPX_BUCKETS);
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_HPXFREE") != 0;
    if (off) return len;
    for (k = 0; k < 4; k++)
        if (g_hpx[b][k].end && g_hpx[b][k].req_end == fe && g_hpx[b][k].a <= addr) {
            u32 e = g_hpx[b][k].end, pg; g_hpx[b][k].end = 0;
            for (pg = fe / GPAGE; pg < e / GPAGE; pg++) if (!page_used(pg)) return len;   /* (the padding is not ours any more) */
            return e - addr;
        }
    {   u64 fend = (u64)addr + len; int j;   /* entries whose allocation this frees whole (freed some other way): gone */
        for (b = 0; b < HPX_BUCKETS; b++) for (j = 0; j < 4; j++)
            if (g_hpx[b][j].end && g_hpx[b][j].a >= addr && g_hpx[b][j].end <= fend) g_hpx[b][j].end = 0;
    }
    return len;
}
u32 mem_alloc(u32 addr, u32 len, int fixed) {
    u32 n, pg0 = 0, k, nreq = 0;
    int found = 0;
    if (!len) return 0;
    u32 al = 1;
    n = (u32)(((u64)len + GPAGE - 1) / GPAGE);
    if (fixed == MEM_ANYWHERE_HPAGE) {               /* Mach vm_allocate: whole host pages, so that a memory entry made
                                                        of it (mach_make_memory_entry_64 works in host pages) starts at
                                                        the allocation and shares nothing else: ATS hands such a page to
                                                        fontd, which writes the font database generation there */
        al = (u32)(g_hpage / GPAGE); nreq = n; n = (n + al - 1) / al * al; fixed = MEM_ANYWHERE;
    }
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        pg0 = addr / GPAGE;
        if ((u64)pg0 + n > (1u << 20)) { pthread_mutex_unlock(&g_mem_lock); return 0; }
        if (fixed == MEM_FIXED_NOREPLACE && !range_free(pg0, n)) { pthread_mutex_unlock(&g_mem_lock); return 0; }
        found = 1;                                  /* MAP_FIXED replaces what is there */
    } else {
        /* first fit from the hint (or the low default), below the stack and dyld's area */
        u32 start = (addr ? addr : 0x00100000u) / GPAGE, limit = 0x8fe00000u / GPAGE, pg;
        static int high = -1;
        if (high < 0) high = !getenv("PPCX_NO_HIGHMEM");
        if ((pg = find_free(start, limit, n, al)) != ~0u) { pg0 = pg; found = 1; }
        else if (addr && (pg = find_free(0x00100000u / GPAGE, limit, n, al)) != ~0u) { pg0 = pg; found = 1; }   /* nothing above the hint: from the bottom */
        /* then above the main stack, as 10.6's kernel went on searching there: 0xc0000000 up to the commpages
           (0xffdef000). Below 0x8fe00000 alone a program got about 2.2 GB (35 pieces of 64 MB, tests/ppc/memq;
           Rosetta gave 2.9 GB, 47 pieces), and Photoshop and Illustrator size their caches from what they can
           get. 0x8fe00000-0xc0000000 stays out: dyld, the frameworks' text and data, the remote arena and the
           stack. PPCX_NO_HIGHMEM=1: as before. */
        else if (high && (pg = find_free(0xc0000000u / GPAGE, 0xffd00000u / GPAGE, n, al)) != ~0u) { pg0 = pg; found = 1; }
    }
    if (!found) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    int reprot = 0;
    {   u32 per = (u32)(g_hpage / GPAGE), hp;           /* (new pages are read-write: their host pages opened while they are
                                                           zeroed, the protections of their neighbours put back after) */
        for (k = 0; k < n; k++) g_gprot[pg0 + k] = 0;
        for (hp = pg0 / per; hp < (pg0 + n + per - 1) / per; hp++)
            if (g_hprot[hp]) { mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; reprot = 1; }
    }
    {   /* host pages with no guest page in use are mapped afresh (zero), in runs: one mmap per run; a new guest
           page in a host page that stayed committed is zeroed (and, under MAP_FIXED, so is a replaced one) */
        u32 per = (u32)(g_hpage / GPAGE), hp, hp0 = pg0 / per, hp1 = (pg0 + n + per - 1) / per, run = 0xffffffffu;
        for (hp = hp0; hp <= hp1; hp++) {
            u32 any = 0;
            if (hp < hp1) for (k = 0; k < per; k++) if (page_used(hp * per + k)) { any = 1; break; }
            if (hp < hp1 && !any) { if (run == 0xffffffffu) run = hp; continue; }
            if (run != 0xffffffffu) {
                if (mmap(g_mem + (size_t)run * g_hpage, (size_t)(hp - run) * g_hpage, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) {
                    pthread_mutex_unlock(&g_mem_lock); return 0;
                }
                { u32 q; for (q = run; q < hp; q++) g_hprot[q] = 0, g_hsteps[q] = 0; }
                run = 0xffffffffu;
            }
            if (hp < hp1) for (k = 0; k < per; k++) {   /* committed already: zero this allocation's pages in it */
                u32 pg = hp * per + k;
                if (pg >= pg0 && pg < pg0 + n) memset(g_mem + (size_t)pg * GPAGE, 0, GPAGE);
            }
        }
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    if (reprot) { u32 per = (u32)(g_hpage / GPAGE), hp; for (hp = pg0 / per; hp < (pg0 + n + per - 1) / per; hp++) hprot_apply(hp); }
    if (nreq && nreq < n) hpx_add(pg0 * GPAGE, (pg0 + nreq) * GPAGE, (pg0 + n) * GPAGE);
    pthread_mutex_unlock(&g_mem_lock);
    return pg0 * GPAGE;
}

/* Mappings of shared objects (files, POSIX shared memory, memory entries) take whole host pages: the guest
   pages past the length asked for belong to the object too. When the guest unmaps such a mapping (its length
   or more, from its start), the whole span goes; before, the padding pages stayed mapped to the object while
   a freed guest page among them was handed out again: Office 2004's ShMem segment (84 bytes) filled with the
   font list, and Word crashed scanning it. */
static struct { u32 a, req, len; } g_fmap[512];
static void fmap_add(u32 a, u32 req, u32 len) {   /* (g_mem_lock held) */
    int k; for (k = 0; k < 512; k++) if (!g_fmap[k].len) { g_fmap[k].a = a; g_fmap[k].req = req; g_fmap[k].len = len; return; }
}
void jit_invalidate(u32 a, u32 len);
void mem_free(u32 addr, u32 len) {
    {   int k; pthread_mutex_lock(&g_mem_lock);
        len = hpx_take(addr, len);
        for (k = 0; k < 512; k++)
            if (g_fmap[k].len && addr <= g_fmap[k].a && (u64)addr + len >= (u64)g_fmap[k].a + g_fmap[k].req &&
                (u64)addr + len < (u64)g_fmap[k].a + g_fmap[k].len) {
                u32 e = g_fmap[k].a + g_fmap[k].len;
                len = e - addr; g_fmap[k].len = 0;
            } else if (g_fmap[k].len && addr <= g_fmap[k].a && (u64)addr + len >= (u64)g_fmap[k].a + g_fmap[k].len) g_fmap[k].len = 0;
        pthread_mutex_unlock(&g_mem_lock);
    }
    jit_invalidate(addr, len);                     /* code there is gone */
    if (mem_remote_arena(addr)) {                  /* (memory another process put here: unmapped again, for the next) */
        u32 a = addr & ~(u32)(g_hpage - 1), e = (u32)(((u64)addr + len + g_hpage - 1) & ~(u64)(g_hpage - 1));
        if (e > REMOTE_HI) e = REMOTE_HI;
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)(g_mem + a), e - a);
        return;
    }
    u32 pg0 = addr / GPAGE, n = (u32)(((u64)len + GPAGE - 1) / GPAGE), per = (u32)(g_hpage / GPAGE), k, hp;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < n && pg0 + k < (1u << 20); k++) { set_used(pg0 + k, 0); g_gprot[pg0 + k] = 0; }
    {   u32 hp1 = (pg0 + n + per - 1) / per, run = 0xffffffffu;   /* decommitted in runs: one mmap per run */
        for (hp = pg0 / per; hp <= hp1; hp++) {
            u32 any = 0;
            if (hp < hp1) for (k = 0; k < per; k++) if (page_used(hp * per + k)) { any = 1; break; }
            if (hp < hp1 && !any) { if (run == 0xffffffffu) run = hp; continue; }
            if (run != 0xffffffffu) { u32 q; mmap(g_mem + (size_t)run * g_hpage, (size_t)(hp - run) * g_hpage, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0); for (q = run; q < hp; q++) g_hprot[q] = 0, g_hsteps[q] = 0; run = 0xffffffffu; }
            if (hp < hp1 && any && g_hprot[hp]) hprot_apply(hp);   /* (a page still in use beside freed ones) */
        }
    }
    pthread_mutex_unlock(&g_mem_lock);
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
int mem_prot_on(void) { static int on = -1; if (on < 0) on = !getenv("PPCX_NO_MPROTECT"); return on; }
static void hprot_apply(u32 hp) {                  /* (g_mem_lock held) */
    u32 per = (u32)(g_hpage / GPAGE), k; int eff = 0, none = 0;
    for (k = 0; k < per; k++) {
        u32 pg = hp * per + k;
        eff |= !page_used(pg) ? 0 : !g_gprot[pg] ? 3 : (g_gprot[pg] & 3);   /* (a page not in use gives no access) */
        if (page_used(pg) && g_gprot[pg] && !(g_gprot[pg] & 3)) none = 1;
    }
    /* a guard page (no access) closes its whole host page; its neighbours' accesses are done one instruction at a
       time (mem_prot_fault 3). Read-only pages beside read-write ones leave the host page read-write. */
    {   static int off = -1; if (off < 0) { const char *e = getenv("PPCX_GUARDSTEP");
            off = e ? !atoi(e) : getenv("PPCX_NO_GUARDSTEP") ? 1 : !strstr(g_exe_path, "/JavaVM.framework/"); }   /* (PPCX_NO_GUARDSTEP=1: guard pages beside open
                                                                                    pages in one host page not enforced) */
        if (none && g_hsteps[hp] != 0xffff && !off) { if (eff) g_guard_closed = 1; eff = 0; } }
    if (eff & PROT_WRITE) eff = PROT_READ | PROT_WRITE;   /* (write-only: read-write) */
    hspin_lock();
    if (eff == (PROT_READ | PROT_WRITE)) { if (g_hprot[hp]) { mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; } hspin_unlock(); return; }
    if (!mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, eff)) g_hprot[hp] = 1;
    hspin_unlock();
}
int mem_protect(u32 addr, u32 len, int prot) {
    u32 pg0 = addr / GPAGE, n = (u32)(((u64)(addr % GPAGE) + len + GPAGE - 1) / GPAGE), per = (u32)(g_hpage / GPAGE), k, hp;
    {   static int lg = -1; if (lg < 0) lg = getenv("PPCX_MPLOG") != 0;    /* (PPCX_MPLOG=1: each call logged) */
        if (lg) fprintf(stderr, "[mprotect] %08x +%x prot %d%s\n", addr, len, prot, mem_remote_arena(addr) ? " (remote arena)" : ""); }
    if (!mem_prot_on() || !len) return 0;
    if ((u64)pg0 + n > (1u << 20)) return -1;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < n; k++) if (!page_used(pg0 + k)) { pthread_mutex_unlock(&g_mem_lock); return -1; }   /* (ENOMEM) */
    {   u32 pe = hpx_pad_end(addr, (pg0 + n) * GPAGE) / GPAGE;    /* (a vm_allocate's or mmap's padding to the host page's end:
                                                                     protected as its last page) */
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
int mem_prot_fault(u32 *pga, int guest_access, int is_write) {
    u32 ga = *pga, hp = (u32)(ga / g_hpage), pg = ga / GPAGE; u8 p;
    /* (this Mac reports a wide access - a block copy, a vector - by its start: one that begins in an open host page
       and runs into a closed one is that one's) */
    if (!g_hprot[hp] && (u64)ga + 256 >= (u64)(hp + 1) * g_hpage && hp + 1 < (1u << 18) && g_hprot[hp + 1]) {
        hp++; ga = hp * (u32)g_hpage; pg = ga / GPAGE; *pga = ga;
    }
    if (!g_hprot[hp]) {
        /* (not marked: a fault of its own - unmapped, a file's end - unless a page in use sits in a host page that
           this Mac has closed: an open by another thread crossed a close (hprot_apply) - then it is ours) */
        mach_vm_address_t ra = (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)hp * g_hpage); mach_vm_size_t rs = 0;
        vm_region_basic_info_data_64_t bi; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t on = MACH_PORT_NULL;
        if (!page_used(pg) || mem_remote_arena(ga)) return 0;
        if (mach_vm_region(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &on) != KERN_SUCCESS
            || ra > (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)hp * g_hpage)) return 0;
        if (bi.protection & (is_write ? VM_PROT_WRITE : VM_PROT_READ)) return 5;   /* (open by now: another thread opened it) */
        if (getenv("PPCX_MPLOG2")) fprintf(stderr, "[mprotect] fault %08x: host page closed but not marked (a race): reopened\n", ga);
        hspin_lock(); g_hprot[hp] = 1; hspin_unlock();
    }
    if (!guest_access) {
        hspin_lock(); mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; hspin_unlock();
        return 2;
    }
    if (!page_used(pg)) {
        if (getenv("PPCX_MPLOG")) { u32 k, per = (u32)(g_hpage / GPAGE); fprintf(stderr, "[mprotect] fault at %08x: page not in use; its host page:", ga);
            for (k = 0; k < per; k++) fprintf(stderr, " %d/%02x", page_used(hp * per + k), g_gprot[hp * per + k]); fprintf(stderr, "\n"); }
        return 4;
    }
    p = g_gprot[pg];
    if (!p || (!is_write && (p & PROT_READ))) {
        if (++g_hsteps[hp] >= 4096) {              /* (a busy page beside the guard: left open, the guard not enforced) */
            g_hsteps[hp] = 0xffff;
            hspin_lock(); mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; hspin_unlock();
            if (getenv("PPCX_MPLOG")) fprintf(stderr, "[mprotect] host page %08x: its open pages are busy; left open\n", hp * (u32)g_hpage);
            return 2;
        }
        return 3;
    }
    return 1;
}
/* host pages closed only for a guard page beside open guest pages (sys.c: a BSD call's EFAULT) */
int mem_guard_any(void) { return g_guard_closed; }
int mem_guard_open_all(void) {
    u32 hp, per = (u32)(g_hpage / GPAGE), k; int n = 0;
    for (hp = 0; hp < (1u << 18); hp++) {
        int none = 0, open = 0;
        if (!g_hprot[hp] || g_hsteps[hp] == 0xffff) continue;
        for (k = 0; k < per; k++) { u32 pg = hp * per + k; if (!page_used(pg)) continue; if (!g_gprot[pg] || (g_gprot[pg] & 3)) open = 1; else none = 1; }
        if (!none || !open) continue;
        g_hsteps[hp] = 0xffff;
        hspin_lock(); mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; hspin_unlock();
        n++;
    }
    return n;
}
int mem_prot_open(u32 ga) {                       /* (an allowed access that cannot be stepped: the host page opened) */
    u32 hp = (u32)(ga / g_hpage);
    hspin_lock(); mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE); g_hprot[hp] = 0; hspin_unlock();
    return 2;
}
/* (cpu.c emu_ldst, in the fault handler: no lock; the host pages of [h, h+n) opened, then given the protection
   hprot_apply would) */
static int hprot_eff(u32 hp) {
    u32 per = (u32)(g_hpage / GPAGE), k; int eff = 0, none = 0;
    for (k = 0; k < per; k++) { u32 pg = hp * per + k; if (!page_used(pg)) continue; eff |= !g_gprot[pg] ? 3 : (g_gprot[pg] & 3); if (g_gprot[pg] && !(g_gprot[pg] & 3)) none = 1; }
    if (eff & PROT_WRITE) eff = PROT_READ | PROT_WRITE;
    if (none && g_hsteps[hp] != 0xffff) eff = 0;   /* (only reached when hprot_apply closed it) */
    return eff;
}
int mem_emu_allowed(u32 a, u32 n, int wr, u32 *bad) {   /* (every guest page the access touches allows it) */
    u32 pg = a / GPAGE, last = (u32)(((u64)a + n - 1) / GPAGE);
    for (; pg <= last; pg++) {
        u8 p = g_gprot[pg];
        if (!page_used(pg) || (p && (wr || !(p & PROT_READ)))) { *bad = pg * GPAGE > a ? pg * GPAGE : a; return 0; }
    }
    return 1;
}
void mem_emu_open(u8 *h, size_t n) {              /* (takes the spin lock; mem_emu_close gives it back) */
    u32 a = (u32)(h - g_mem), hp = (u32)(a / g_hpage), he = (u32)(((u64)a + n - 1) / g_hpage);
    hspin_lock();
    for (; hp <= he; hp++) if (g_hprot[hp]) mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, PROT_READ | PROT_WRITE);
}
void mem_emu_close(u8 *h, size_t n) {
    u32 a = (u32)(h - g_mem), hp = (u32)(a / g_hpage), he = (u32)(((u64)a + n - 1) / g_hpage);
    for (; hp <= he; hp++) if (g_hprot[hp]) { int eff = hprot_eff(hp); if (eff != (PROT_READ | PROT_WRITE)) mprotect(g_mem + (size_t)hp * g_hpage, g_hpage, eff); }
    hspin_unlock();
}
u32 mem_hpage_of(u32 ga) { return (u32)(ga / g_hpage); }

int mem_mapped(u32 addr, u32 len) {
    u64 end = (u64)addr + (len ? len : 1);
    if (end > 0x100000000ull) return 0;
    u32 pg = addr / GPAGE, last = (u32)((end - 1) / GPAGE);
    for (; pg <= last; pg++) if (!page_used(pg)) return 0;
    return 1;
}

u32 mem_strlen(u32 a) { return (u32)strlen((char *)GPTR(a)); }
void mem_copyin(void *dst, u32 a, size_t n) { memcpy(dst, GPTR(a), n); }
void mem_copyout(u32 a, const void *src, size_t n) { memcpy(GPTR(a), src, n); }

/* the allocated run of pages at or above addr: 0 if none */
int mem_region(u32 addr, u32 *start, u32 *len) {
    u32 pg = addr / GPAGE, e;
    pthread_mutex_lock(&g_mem_lock);
    while (pg < (1u << 20) && !page_used(pg)) pg++;
    if (pg >= (1u << 20)) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    for (e = pg; e < (1u << 20) && page_used(e); e++) ;
    pthread_mutex_unlock(&g_mem_lock);
    *start = pg * GPAGE; *len = (e - pg) * GPAGE;
    return 1;
}

/* map a host memory object (a named entry another process or we made) into guest memory: shared,
   as vm_map does. The host maps whole 16 KB pages, so the guest address must be host-page aligned;
   an anywhere request gets such an address. Returns the guest address, 0 on failure. */
#include <mach/mach.h>
u32 mem_map_object(u32 obj, u32 addr, u32 len, u64 off, int fixed) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    mach_vm_address_t ha;
    kern_return_t kr;
    if (!len) return 0;
    u32 req = len;
    len = (u32)(((u64)len + g_hpage - 1) & ~(u64)(g_hpage - 1));
    n = len / GPAGE;
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        if (addr % g_hpage) { pthread_mutex_unlock(&g_mem_lock); TR(1, "[mem] vm_map of an object at %08x: not host-page aligned\n", addr); return 0; }
        pg0 = addr / GPAGE;
        if (fixed == MEM_FIXED_NOREPLACE && !range_free(pg0, n)) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    } else {
        u32 pg, limit = 0x8fe00000u / GPAGE, found = 0;
        for (pg = (addr ? addr : 0x00100000u) / GPAGE; pg + n <= limit; pg += per) if (range_free(pg, n)) { pg0 = pg; found = 1; break; }
        if (!found) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    }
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
        kr = mach_vm_map(mach_task_self(), &h2, req, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | VM_FLAGS_RETURN_DATA_ADDR, obj, off, FALSE,
                         VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY);
        TR(1, "[mem] mach_vm_map of object %#x, %#x bytes (smaller than a host page) -> %#x at +%#llx\n", obj, req, kr, (unsigned long long)(h2 - ha));
        if (!kr && h2 != ha) {
            u32 d = (u32)(h2 - ha);
            for (k = 0; k < n; k++) set_used(pg0 + k, 1);
            fmap_add(pg0 * GPAGE, d + req, n * GPAGE);
            pthread_mutex_unlock(&g_mem_lock);
            return pg0 * GPAGE + d;
        }
    }
    if (kr) {
        mach_port_type_t t = 0; kern_return_t k2 = mach_port_type(mach_task_self(), obj, &t);
        pthread_mutex_unlock(&g_mem_lock);
        TR(1, "[mem] mach_vm_map of object %#x (type %#x/%#x) len %#x off %#llx: %#x\n", obj, t, k2, len, (unsigned long long)off, kr);
        return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    fmap_add(pg0 * GPAGE, req, n * GPAGE);
    pthread_mutex_unlock(&g_mem_lock);
    return pg0 * GPAGE;
}

/* host memory (page-aligned, ours: a received message's out-of-line data) moved into guest memory without
   copying: remapped at a host-page-aligned guest address. The host mapping at src is gone afterwards (as
   vm_deallocate would leave it). Returns the guest address, 0 on failure (the caller copies instead). */
u32 mem_take_host(void *src, u32 len) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg, pg0 = 0, k, found = 0, limit = 0x8fe00000u / GPAGE;
    mach_vm_address_t ha; vm_prot_t cur, max; kern_return_t kr; size_t rl;
    if (!len || ((uintptr_t)src & (g_hpage - 1))) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1); n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if ((pg = find_free(0x00100000u / GPAGE, limit, n, per)) != ~0u) { pg0 = pg; found = 1; }
    if (!found) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    ha = (mach_vm_address_t)(uintptr_t)(g_mem + (size_t)pg0 * GPAGE);
    kr = mach_vm_remap(mach_task_self(), &ha, rl, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                       (mach_vm_address_t)(uintptr_t)src, FALSE, &cur, &max, VM_INHERIT_COPY);
    if (kr) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    mach_vm_protect(mach_task_self(), ha, rl, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    pthread_mutex_unlock(&g_mem_lock);
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)src, rl);
    return pg0 * GPAGE;
}

/* a shared mapping of a file descriptor (POSIX shared memory: securityd's notification segment, ColorSync's
   profile cache) at a host-page-aligned guest address. Returns the guest address, 0 on failure. fd -1: shared
   anonymous memory (MAP_SHARED|MAP_ANON, seen by a forked child). */
/* SysV shared memory (shmat): the host's segment attached in the guest's space, at host-page alignment.
   Returns the guest address, 0 on failure. mem_unmap_shm: shmdt and the range given back. */
#include <sys/shm.h>
static struct { u32 a, len; } g_shm_maps[64];
u32 mem_map_shm(int id, u32 len, int rdonly) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0, pg, k; size_t rl; void *h, *r;
    if (!len) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1); n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if ((pg = find_free(0x00100000u / GPAGE, 0x8fe00000u / GPAGE, n, per)) == ~0u) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    pg0 = pg; h = g_mem + (size_t)pg0 * GPAGE;
    munmap(h, rl);
    r = shmat(id, h, rdonly ? SHM_RDONLY : 0);
    if (r != h) {
        if (r != (void *)-1) shmdt(r);
        mmap(h, rl, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
        pthread_mutex_unlock(&g_mem_lock); return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    for (k = 0; k < 64; k++) if (!g_shm_maps[k].len) { g_shm_maps[k].a = pg0 * GPAGE; g_shm_maps[k].len = (u32)rl; break; }
    pthread_mutex_unlock(&g_mem_lock);
    return pg0 * GPAGE;
}
int mem_unmap_shm(u32 a) {
    int k; u32 len = 0;
    pthread_mutex_lock(&g_mem_lock);
    for (k = 0; k < 64; k++) if (g_shm_maps[k].len && g_shm_maps[k].a == a) { len = g_shm_maps[k].len; g_shm_maps[k].len = 0; break; }
    pthread_mutex_unlock(&g_mem_lock);
    if (!len) { errno = EINVAL; return -1; }
    if (shmdt(g_mem + a)) return -1;
    mmap(g_mem + a, len, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
    mem_free(a, len);
    return 0;
}
u32 mem_map_fd(u32 addr, u32 len, int prot, int fd, s64 off, int fixed) {
    u32 per = (u32)(g_hpage / GPAGE), n, pg0 = 0, k;
    size_t rl;
    if (!len || (off & (s64)(g_hpage - 1))) return 0;
    rl = ((size_t)len + g_hpage - 1) & ~(g_hpage - 1); n = (u32)(rl / GPAGE);
    pthread_mutex_lock(&g_mem_lock);
    if (fixed) {
        if (addr % g_hpage) { pthread_mutex_unlock(&g_mem_lock); return 0; }
        pg0 = addr / GPAGE;
    } else {
        u32 pg, limit = 0x8fe00000u / GPAGE, found = 0;
        if ((pg = find_free((addr ? addr : 0x00100000u) / GPAGE, limit, n, per)) != ~0u) { pg0 = pg; found = 1; }
        if (!found) { pthread_mutex_unlock(&g_mem_lock); return 0; }
    }
    if (mmap(g_mem + (size_t)pg0 * GPAGE, rl, (prot & 3) ? (prot & 3) : PROT_READ, MAP_SHARED | MAP_FIXED | (fd < 0 ? MAP_ANON : 0), fd, off) == MAP_FAILED) {
        mmap(g_mem + (size_t)pg0 * GPAGE, rl, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
        pthread_mutex_unlock(&g_mem_lock); return 0;
    }
    for (k = 0; k < n; k++) set_used(pg0 + k, 1);
    fmap_add(pg0 * GPAGE, len, n * GPAGE);
    pthread_mutex_unlock(&g_mem_lock);
    return pg0 * GPAGE;
}
