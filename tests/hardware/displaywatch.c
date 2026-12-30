/* displaywatch.c - watches every display's gamma table, mode, place and capture while something else runs, on real
   hardware. Reads only. A line for each change; at the end (SIGTERM/SIGINT, or -t seconds) a verdict: exit 0 if every
   display is as it was at the start and no table ever held an impossible value, 1 if not.
   clang -Wno-deprecated-declarations -framework ApplicationServices displaywatch.c -o displaywatch */
#include <ApplicationServices/ApplicationServices.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define MAXD 16
#define CAP 1024
typedef struct { CGDirectDisplayID id; int on, main, cap, mode, w, h, x, y, pw, bad; uint32_t n, hash; float t[3 * CAP]; } st_t;
static volatile sig_atomic_t g_stop;
static void stop(int s) { (void)s; g_stop = 1; }

static int read_all(st_t *s) {
    CGDirectDisplayID d[MAXD];
    uint32_t n = 0, i, j, k;
    if (CGGetOnlineDisplayList(MAXD, d, &n)) return 0;
    for (i = 0; i < n; i++) {
        st_t *p = &s[i];
        CGRect b = CGDisplayBounds(d[i]);
        CGDisplayModeRef m = CGDisplayCopyDisplayMode(d[i]);
        memset(p, 0, sizeof *p);
        p->id = d[i];
        p->on = CGDisplayIsActive(d[i]);
        p->main = CGDisplayIsMain(d[i]);
        p->cap = CGDisplayIsCaptured(d[i]);
        p->x = b.origin.x, p->y = b.origin.y, p->w = b.size.width, p->h = b.size.height;
        if (m) p->mode = CGDisplayModeGetIODisplayModeID(m), p->pw = (int)CGDisplayModeGetPixelWidth(m), CGDisplayModeRelease(m);
        if (CGGetDisplayTransferByTable(d[i], CAP, p->t, p->t + CAP, p->t + 2 * CAP, &p->n)) p->bad = -1;
        p->hash = 2166136261u;
        for (k = 0; k < 3; k++)
            for (j = 0; j < p->n; j++) {
                float v = p->t[k * CAP + j];
                uint32_t u;
                memcpy(&u, &v, 4);
                p->hash = (p->hash ^ u) * 16777619u;
                if (!(v >= -0.001f && v <= 1.001f)) p->bad++; /* (NaN too) */
            }
        /* all black, or white where black belongs */
        if (p->n > 1 && (p->t[p->n - 1] < 0.05f || p->t[0] > 0.5f)) p->bad++;
    }
    return (int)n;
}

static void show(double t, const st_t *p, const char *why) {
    printf("%7.2f display %u%s %s: %dx%d at %d,%d mode %d px %d captured %d gamma n %u hash %08x bad %d first %g %g %g last %g %g %g\n",
        t, p->id, p->main ? " (main)" : "", why, p->w, p->h, p->x, p->y, p->mode, p->pw, p->cap, p->n, p->hash, p->bad, p->t[0],
        p->t[CAP], p->t[2 * CAP], p->n ? p->t[p->n - 1] : 0, p->n ? p->t[CAP + p->n - 1] : 0, p->n ? p->t[2 * CAP + p->n - 1] : 0);
    fflush(stdout);
}

static int same(const st_t *a, const st_t *b) {
    return a->id == b->id && a->main == b->main && a->cap == b->cap && a->mode == b->mode && a->x == b->x && a->y == b->y &&
           a->w == b->w && a->h == b->h && a->hash == b->hash && a->bad == b->bad && a->on == b->on;
}

int main(int c, char **v) {
    static st_t first[MAXD], last[MAXD], now[MAXD];
    double t0 = CFAbsoluteTimeGetCurrent(), max = c > 2 && !strcmp(v[1], "-t") ? atof(v[2]) : 1e9;
    int n0 = read_all(first), nl = n0, i, n, everbad = 0, r;
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    memcpy(last, first, sizeof first);
    for (i = 0; i < n0; i++) show(0, &first[i], "start"), everbad |= first[i].bad;
    while (!g_stop && CFAbsoluteTimeGetCurrent() - t0 < max) {
        usleep(100000);
        n = read_all(now);
        for (i = 0; i < n || i < nl; i++)
            if (n != nl || !same(&now[i], &last[i])) show(CFAbsoluteTimeGetCurrent() - t0, &now[i], "changed"), everbad |= now[i].bad;
        memcpy(last, now, sizeof now);
        nl = n;
    }
    for (r = everbad || nl != n0, i = 0; i < n0; i++)
        if (!same(&first[i], &last[i])) show(CFAbsoluteTimeGetCurrent() - t0, &last[i], "NOT AS BEFORE"), r = 1;
    printf("%s\n", r ? "FAILED" : "ok: every display as before, no impossible gamma value");
    return r;
}
