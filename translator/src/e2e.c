/* What the end-to-end tests (tests/e2e) read from inside a running app. Off unless PPCX_E2E_DIR is set,
   or ~/Library/Caches/Behistun/e2e-dir names a folder (while a test runs); then, in that folder:
     hb-PID       16 bytes, mmapped: the time (CLOCK_UPTIME_RAW ns) the guest last asked for an event
                  (CGSGetNextEventRecordInternal / CGEventCreateNextEvent: Carbon and Cocoa event loops
                  both end there), and how many it asked for. A hang is a heartbeat that stops moving.
     audio-PID.tsv  once a second per sound source ("au" output units and HAL IOProcs, "snd" the Sound
                  Manager): frames played to the Mac, RMS and peak level, guest frames taken and the rate the
                  guest said they are in. Played music runs too fast when guest frames taken per second is
                  well above the guest rate; silence is RMS 0 while a source runs.
     audio-PID-SRC.wav  the first PPCX_E2E_WAVSECS (default 60) seconds actually played, 44.1 kHz float stereo.
     gl-PID.tsv   once a second: OpenGL buffer swaps, and how many of the frames read back to a window differed
                  from the one before (what the app drew changed). */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/mman.h>

static int g_on = -1;
static char g_dir[900];

static int e2e_on(void) {
    if (g_on < 0) {
        const char *d = getenv("PPCX_E2E_DIR");
        g_on = d && *d ? 1 : 0;
        if (g_on)
            snprintf(g_dir, sizeof g_dir, "%s", d);
        else { /* an app opened through Launch Services (a launcher, a patched app) gets no environment from
                  the test: the test names its folder in ~/Library/Caches/Behistun/e2e-dir while it runs */
            char p[1024];
            FILE *f;
            const char *h = getenv("HOME");
            snprintf(p, sizeof p, "%s/Library/Caches/Behistun/e2e-dir", h ? h : "");
            if (h && (f = fopen(p, "r"))) {
                if (fgets(g_dir, sizeof g_dir, f)) {
                    g_dir[strcspn(g_dir, "\r\n")] = 0;
                    g_on = g_dir[0] == '/';
                }
                fclose(f);
            }
        }
    }
    return g_on;
}

static u64 now_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

/* the test's folder has appenv (NAME=VALUE lines): set them in an app that came without them (one Launch
   Services opened), and send its stderr to app-PID.log there unless PPCX_STDERR says otherwise */
void e2e_appenv(void) {
    char p[1024], l[2048];
    FILE *f;
    if (!e2e_on()) return;
    snprintf(p, sizeof p, "%s/appenv", g_dir);
    if (!(f = fopen(p, "r"))) return;
    while (fgets(l, sizeof l, f)) {
        char *eq = strchr(l, '=');
        l[strcspn(l, "\r\n")] = 0;
        if (!eq || eq == l) continue;
        *eq = 0;
        setenv(l, eq + 1, 0);
    }
    fclose(f);
    if (!getenv("PPCX_STDERR")) {
        snprintf(p, sizeof p, "%s/app-%d.log", g_dir, getpid());
        setenv("PPCX_STDERR", p, 1);
    }
}

/* ---- event heartbeat ---- */
static volatile u64 *g_heartbeat;

void e2e_event_fetch(void) {
    if (!e2e_on()) return;
    if (!g_heartbeat) {
        static int failed;
        char p[1024];
        int fd;
        if (failed) return;
        snprintf(p, sizeof p, "%s/hb-%d", g_dir, getpid());
        fd = open(p, O_RDWR | O_CREAT, 0644);
        if (fd < 0 || ftruncate(fd, 16)) {
            failed = 1;
            if (fd >= 0) close(fd);
            return;
        }
        g_heartbeat = (volatile u64 *)mmap(0, 16, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (g_heartbeat == MAP_FAILED) {
            g_heartbeat = 0;
            failed = 1;
            return;
        }
    }
    g_heartbeat[0] = now_ns();
    g_heartbeat[1]++;
}

/* ---- audio ---- */
typedef struct {
    const char *name;
    double frames, sumsq, peak, gframes, grate;
    FILE *wav;
    u32 wavframes;
} src_t;

static src_t g_sources[2] = {{"au", 0, 0, 0, 0, 0, 0, 0}, {"snd", 0, 0, 0, 0, 0, 0, 0}};
static pthread_mutex_t g_e2e_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_events_file;
static u64 g_start_time, g_last;

/* Writes the header of a WAV file with stereo Float32 frames. */
static void wav_header(FILE *f, u32 frames) {
    u32 data = frames * 8, v;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f);
    v = 36 + data;
    fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    v = 16;
    fwrite(&v, 4, 1, f);
    {
        u16 fmt = 3, ch = 2;
        fwrite(&fmt, 2, 1, f);
        fwrite(&ch, 2, 1, f);
    }
    v = 44100;
    fwrite(&v, 4, 1, f);
    v = 44100 * 8;
    fwrite(&v, 4, 1, f);
    {
        u16 ba = 8, bits = 32;
        fwrite(&ba, 2, 1, f);
        fwrite(&bits, 2, 1, f);
    }
    fwrite("data", 1, 4, f);
    fwrite(&data, 4, 1, f);
    fseek(f, 0, SEEK_END);
}

static void flush_locked(u64 t) { /* one line per source with anything this second */
    int i;
    if (!g_events_file) {
        char p[1024];
        snprintf(p, sizeof p, "%s/audio-%d.tsv", g_dir, getpid());
        if (!(g_events_file = fopen(p, "w"))) return;
        fprintf(g_events_file, "t\tsrc\tframes\trms\tpeak\tguest_frames\tguest_rate\n");
    }
    for (i = 0; i < 2; i++) {
        src_t *s = &g_sources[i];
        if (s->frames == 0 && s->gframes == 0) continue;
        fprintf(g_events_file, "%.1f\t%s\t%.0f\t%.4f\t%.4f\t%.0f\t%.0f\n", (t - g_start_time) / 1e9, s->name, s->frames,
            s->frames ? sqrt(s->sumsq / (2 * s->frames)) : 0, s->peak, s->gframes, s->grate);
        s->frames = s->sumsq = s->peak = s->gframes = 0;
    }
    fflush(g_events_file);
}

static void tick_locked(void) {
    u64 t = now_ns();
    if (!g_start_time) g_start_time = g_last = t;
    if (t - g_last >= 1000000000ull) {
        flush_locked(t);
        g_last = t;
    }
}

void e2e_audio_out(int src, const float *lr, u32 n) { /* stereo frames played to the Mac (audio thread) */
    static int wavsecs = -1;
    u32 i;
    src_t *s;
    if (!e2e_on() || src < 0 || src > 1 || pthread_mutex_trylock(&g_e2e_lock))
        return; /* (never block the audio thread) */
    s = &g_sources[src];
    for (i = 0; i < 2 * n; i++) {
        double v = lr[i];
        s->sumsq += v * v;
        if (fabs(v) > s->peak) s->peak = fabs(v);
    }
    s->frames += n;
    if (wavsecs < 0) {
        const char *e = getenv("PPCX_E2E_WAVSECS");
        wavsecs = e ? atoi(e) : 60;
    }
    if (wavsecs > 0 && s->wavframes < (u32)wavsecs * 44100) {
        int any = 0;
        for (i = 0; i < 2 * n && !any; i++) any = lr[i] != 0.f;
        if (any || s->wav) { /* (start the file at the first sound) */
            if (!s->wav) {
                char p[1024];
                snprintf(p, sizeof p, "%s/audio-%d-%s.wav", g_dir, getpid(), s->name);
                if ((s->wav = fopen(p, "w+b"))) wav_header(s->wav, 0);
            }
            if (s->wav) {
                fwrite(lr, 8, n, s->wav);
                s->wavframes += n;
                if (s->wavframes % 44100 < n || s->wavframes >= (u32)wavsecs * 44100) {
                    wav_header(s->wav, s->wavframes);
                    fflush(s->wav);
                }
            }
        }
    }
    tick_locked();
    pthread_mutex_unlock(&g_e2e_lock);
}

void e2e_audio_guest(int src, u32 frames, double rate) { /* frames the guest produced, at its own rate */
    if (!e2e_on() || src < 0 || src > 1) return;
    pthread_mutex_lock(&g_e2e_lock);
    g_sources[src].gframes += frames;
    if (rate > 0) g_sources[src].grate = rate;
    tick_locked();
    pthread_mutex_unlock(&g_e2e_lock);
}

/* ---- OpenGL frames ---- */
static unsigned long g_glchanged;
static u32 g_glhash;

void e2e_gl_frame(const unsigned char *rgba, int w, int h) { /* a frame read back: did its picture change? */
    u32 hsh = 2166136261u;
    int x, y;
    if (!e2e_on() || !rgba || w <= 0 || h <= 0) return;
    for (y = 0; y < h; y += h / 24 + 1)
        for (x = 0; x < w; x += w / 32 + 1) {
            const unsigned char *p = rgba + ((size_t)y * w + x) * 4;
            hsh = (hsh ^ (p[0] | p[1] << 8 | p[2] << 16)) * 16777619u;
        }
    if (hsh != g_glhash) {
        g_glhash = hsh;
        g_glchanged++;
    }
}

void e2e_gl_swap(void) {
    static FILE *f;
    static u64 t0, last;
    static unsigned long n;
    u64 t;
    if (!e2e_on()) return;
    t = now_ns();
    n++;
    if (!t0) { t0 = last = t; }
    if (t - last >= 1000000000ull) {
        if (!f) {
            char p[1024];
            snprintf(p, sizeof p, "%s/gl-%d.tsv", g_dir, getpid());
            f = fopen(p, "w");
            if (f) fprintf(f, "t\tswaps\tchanged\n");
        }
        if (f) {
            fprintf(f, "%.1f\t%lu\t%lu\n", (t - t0) / 1e9, n, g_glchanged);
            fflush(f);
        }
        n = 0;
        g_glchanged = 0;
        last = t;
    }
}
