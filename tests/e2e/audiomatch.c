/* audiomatch REF.wav CAPTURE.wav [FROM_SECS LEN_SECS] - at what speed does the captured sound play the
   reference? Compares loudness envelopes (100 per second) of a stretch of the capture with the reference at
   speeds 0.40-2.50 and every offset, and prints the best: "speed 1.00 corr 0.93 at 12.3 s of the reference".
   Music that plays 9% too fast shows speed 1.09 (48000 Hz audio played as 44100). Both files: 32-bit float or
   16-bit PCM WAV (afconvert -d LEF32 -f WAVE makes one from an MP3).
   Build: clang -O2 -o audiomatch audiomatch.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

static float *load_env(const char *path, int *n_out, double *rate_out) {
    FILE *f = fopen(path, "rb");
    unsigned char h[12];
    uint16_t fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    if (!f || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fprintf(stderr, "%s: not a WAV\n", path);
        exit(1);
    }
    for (;;) {
        unsigned char c[8];
        uint32_t sz;
        if (fread(c, 1, 8, f) != 8) {
            fprintf(stderr, "%s: no data\n", path);
            exit(1);
        }
        memcpy(&sz, c + 4, 4);
        if (!memcmp(c, "fmt ", 4)) {
            unsigned char b[40];
            size_t r = fread(b, 1, sz < 40 ? sz : 40, f);
            (void)r;
            memcpy(&fmt, b, 2);
            memcpy(&ch, b + 2, 2);
            memcpy(&rate, b + 4, 4);
            memcpy(&bits, b + 14, 2);
            if (fmt == 0xfffe && sz >= 26) {
                uint16_t sub;
                memcpy(&sub, b + 24, 2);
                fmt = sub;
            }
            if (sz > 40) fseek(f, sz - 40, SEEK_CUR);
            continue;
        }
        if (memcmp(c, "data", 4)) {
            fseek(f, sz + (sz & 1), SEEK_CUR);
            continue;
        }
        {
            int bps = bits / 8, fr = (int)(sz / (bps * ch)), win = (int)(rate / 100), i, k, n = fr / win;
            float *env = calloc(n + 1, sizeof *env);
            unsigned char *buf = malloc((size_t)win * bps * ch);
            for (i = 0; i < n; i++) {
                double e = 0;
                if (fread(buf, bps * ch, win, f) != (size_t)win) {
                    n = i;
                    break;
                }
                for (k = 0; k < win * ch; k++) {
                    double v = 0;
                    if (fmt == 3 && bits == 32) {
                        float x;
                        memcpy(&x, buf + 4 * k, 4);
                        v = x;
                    } else if (bits == 16) {
                        int16_t x;
                        memcpy(&x, buf + 2 * k, 2);
                        v = x / 32768.0;
                    }
                    e += v * v;
                }
                env[i] = (float)sqrt(e / (win * ch));
            }
            free(buf);
            fclose(f);
            *n_out = n;
            *rate_out = rate;
            return env;
        }
    }
}

static double corr(const float *a, const float *b, int n) {
    double ma = 0, mb = 0, sab = 0, saa = 0, sbb = 0;
    int i;
    for (i = 0; i < n; i++) {
        ma += a[i];
        mb += b[i];
    }
    ma /= n;
    mb /= n;
    for (i = 0; i < n; i++) {
        double x = a[i] - ma, y = b[i] - mb;
        sab += x * y;
        saa += x * x;
        sbb += y * y;
    }
    return saa > 0 && sbb > 0 ? sab / sqrt(saa * sbb) : 0;
}

int main(int argc, char **argv) {
    int nr, nc, from, len, best_off = 0, i;
    double rr, rc, best = -2, best_s = 0, s;
    float *ref, *cap, *rs;
    if (argc < 3) {
        fprintf(stderr, "usage: audiomatch REF.wav CAPTURE.wav [FROM_SECS LEN_SECS]\n");
        return 2;
    }
    ref = load_env(argv[1], &nr, &rr);
    cap = load_env(argv[2], &nc, &rc);
    from = argc > 3 ? (int)(atof(argv[3]) * 100) : 0;
    len = argc > 4 ? (int)(atof(argv[4]) * 100) : nc - from;
    if (from + len > nc) len = nc - from;
    if (len < 300) {
        fprintf(stderr, "capture too short (%d s)\n", len / 100);
        return 1;
    }
    rs = malloc(sizeof *rs * len);
    for (s = 0.40; s <= 2.501; s += 0.005) { /* capture second t is reference second off + t * s */
        int span = (int)(len * s) + 2, off;
        for (off = 0; off + span < nr; off += 2) {
            double c;
            for (i = 0; i < len; i++) {
                double p = off + i * s;
                int k = (int)p;
                double fr = p - k;
                rs[i] = (float)(ref[k] * (1 - fr) + ref[k + 1] * fr);
            }
            c = corr(cap + from, rs, len);
            if (c > best) {
                best = c;
                best_s = s;
                best_off = off;
            }
        }
    }
    printf("speed %.3f corr %.3f at %.1f s of the reference (capture %.1f-%.1f s)\n", best_s, best, best_off / 100.0,
        from / 100.0, (from + len) / 100.0);
    return 0;
}
