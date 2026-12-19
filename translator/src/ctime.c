/* ctime.c - CarbonCore's time conversions, natively.
   The guest's timebase runs at 1 GHz (cpu.c), so AbsoluteTime is nanoseconds. CarbonCore converts with
   long double (__gcc_qmul, __gcc_qadd, __fixunstfdi) and 64-bit division in software: Build-a-lot 2
   polls UpTime + AbsoluteToNanoseconds about 100,000 times a second while it loads, and those took
   half its time under ppcx (its loading bar crawled). Structures come back through a hidden pointer
   (r3); an AbsoluteTime argument takes two registers (high, low). PPCX_NO_CTIME=1 turns it off. */
#include "ppcx.h"
#include <stdlib.h>
#include <time.h>
#include <stdio.h>
#include <pthread.h>

int ctime_on(void) { return !getenv("PPCX_NO_CTIME"); }
static u64 now_ns(void) { struct timespec ts; clock_gettime(CLOCK_UPTIME_RAW, &ts); return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec; }
static void put64(u32 a, u64 v) { if (a) { st32(a, (u32)(v >> 32)); st32(a + 4, (u32)v); } }
static u64 arg64(cpu_t *c, int r) { return (u64)c->gpr[r] << 32 | c->gpr[r + 1]; }
static s32 to_duration(u64 ns) {                    /* negative microseconds while they fit, else milliseconds */
    u64 us = ns / 1000, ms;
    if (us <= 0x7fffffffull) return us ? -(s32)us : 0;
    ms = ns / 1000000;
    return ms >= 0x7fffffffull ? 0x7fffffff : (s32)ms;
}
/* ---- the millisecond clock of games after 24.8 days of uptime (ported from liboah's uptime fix) ----
   Duration is a signed 32-bit count of milliseconds, so AbsoluteToDuration answers kDurationForever
   (0x7fffffff) for any time past 2^31 ms: on a Mac up for more than 24.8 days AbsoluteToDuration(UpTime()) -
   the millisecond clock of many games ported from Windows (GetTickCount / timeGetTime) - stops, and
   Build-a-lot 2 waits forever at its first logo screen (as it did on Snow Leopard after that long). When the
   Mac has been up for 2^30 ms (12.4 days) or more at the app's start, an AbsoluteTime handed to
   AbsoluteToDuration that is at least the start time minus one hour is taken as an UpTime() reading and
   counted from that point: such a clock starts at one hour and runs for 24 days. Differences of two readings
   are unchanged. PPCX_NO_UPTIMEFIX=1 turns it off; PPCX_UPTIMEFIX=1 turns it on whatever the uptime
   (testing; tests/ppc/uptime); PPCX_UPTIMEFIX_LOG=1 says when it is on. */
static u64 g_uptime_base;                          /* AbsoluteTime readings from here on are rebased to 0 */
static int g_uptime_rebase;
static pthread_once_t g_uptime_once = PTHREAD_ONCE_INIT;
static void uptime_init(void) {
    const u64 hour = 3600000000000ull;              /* in nanoseconds */
    u64 now = now_ns();
    if (getenv("PPCX_NO_UPTIMEFIX") || (now / 1000000ull < (1ull << 30) && !getenv("PPCX_UPTIMEFIX"))) return;   /* (up for less than 12.4 days) */
    g_uptime_base = now > hour ? now - hour : 0;
    g_uptime_rebase = 1;
    if (getenv("PPCX_UPTIMEFIX_LOG")) fprintf(stderr, "[uptime] up for %llu h: AbsoluteToDuration counts UpTime() readings from 1 h before the start\n", (unsigned long long)(now / hour));
}
static u64 uptime_rebased(u64 t) {
    pthread_once(&g_uptime_once, uptime_init);
    return g_uptime_rebase && t >= g_uptime_base ? t - g_uptime_base : t;
}

void ctime_fix_uptime(cpu_t *c) { put64(c->gpr[3], now_ns()); hook_skip(c->gpr[3]); }                 /* UpTime() -> AbsoluteTime */
void ctime_fix_ident(cpu_t *c) { put64(c->gpr[3], arg64(c, 4)); hook_skip(c->gpr[3]); }               /* AbsoluteToNanoseconds, NanosecondsToAbsolute */
void ctime_fix_abs2dur(cpu_t *c) { hook_skip((u32)to_duration(uptime_rebased(arg64(c, 3)))); }       /* AbsoluteToDuration(AbsoluteTime) */
void ctime_fix_dur2abs(cpu_t *c) {                                                                    /* DurationToAbsolute(Duration) */
    s32 d = (s32)c->gpr[4]; u64 ns;
    if (d == 0x7fffffff) ns = 0xffffffffffffffffull;   /* durationForever */
    else ns = d >= 0 ? (u64)d * 1000000ull : (u64)(-(s64)d) * 1000ull;
    put64(c->gpr[3], ns); hook_skip(c->gpr[3]);
}
void ctime_fix_deltans(cpu_t *c) {                                                                    /* AbsoluteDeltaToNanoseconds(left, right) */
    u64 l = arg64(c, 4), r = arg64(c, 6);
    put64(c->gpr[3], l > r ? l - r : 0); hook_skip(c->gpr[3]);
}
void ctime_fix_deltadur(cpu_t *c) {                                                                   /* AbsoluteDeltaToDuration(left, right) */
    u64 l = arg64(c, 3), r = arg64(c, 5);
    hook_skip((u32)to_duration(l > r ? l - r : 0));
}
void ctime_fix_microseconds(cpu_t *c) { put64(c->gpr[3], now_ns() / 1000); hook_skip(0); }           /* Microseconds(UnsignedWide *) */

/* libgcc's 64-bit division (__udivmoddi4 and the rest), natively: software loops in the guest. Build-a-lot 2
   spent a fifth of its time in __udivmoddi4. a in r3:r4, b in r5:r6; the result in r3:r4. */
static void ret64(cpu_t *c, u64 v) { c->gpr[4] = (u32)v; hook_skip((u32)(v >> 32)); }
void div_fix_udivmoddi4(cpu_t *c) {               /* (u64 a, u64 b, u64 *rem) */
    u64 a = arg64(c, 3), b = arg64(c, 5); u32 rp = c->gpr[7];
    if (!b) return;                                /* (the guest's own: its trap) */
    if (rp) put64(rp, a % b);
    ret64(c, a / b);
}
void div_fix_udivdi3(cpu_t *c) { u64 a = arg64(c, 3), b = arg64(c, 5); if (!b) return; ret64(c, a / b); }
void div_fix_umoddi3(cpu_t *c) { u64 a = arg64(c, 3), b = arg64(c, 5); if (!b) return; ret64(c, a % b); }
void div_fix_divdi3(cpu_t *c) { s64 a = (s64)arg64(c, 3), b = (s64)arg64(c, 5); if (!b || (a == INT64_MIN && b == -1)) return; ret64(c, (u64)(a / b)); }
void div_fix_moddi3(cpu_t *c) { s64 a = (s64)arg64(c, 3), b = (s64)arg64(c, 5); if (!b || (a == INT64_MIN && b == -1)) return; ret64(c, (u64)(a % b)); }
