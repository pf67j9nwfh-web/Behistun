/* qtplay MOVIE [SECS]: play a QuickTime movie into an offscreen GWorld and print, twice a second, the movie
   time, its rate and a checksum of the picture - does the movie's clock run, do frames change.
   Build (Snow Leopard): gcc -arch ppc -o qtplay qtplay.c -framework QuickTime -framework Carbon */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

int main(int argc, char **argv) {
    FSRef ref;
    FSSpec spec;
    short rf = 0;
    Movie m = 0;
    OSErr e;
    GWorldPtr gw = 0;
    Rect r;
    double secs = argc > 2 ? atof(argv[2]) : 6, t0, last = 0;
    if (argc < 2) return 2;
    EnterMovies();
    if (FSPathMakeRef((const UInt8 *)argv[1], &ref, 0)) {
        printf("no file\n");
        return 1;
    }
    FSGetCatalogInfo(&ref, kFSCatInfoNone, 0, 0, &spec, 0);
    e = OpenMovieFile(&spec, &rf, fsRdPerm);
    if (e) {
        printf("OpenMovieFile %d\n", e);
        return 1;
    }
    e = NewMovieFromFile(&m, rf, 0, 0, newMovieActive, 0);
    if (e) {
        printf("NewMovieFromFile %d\n", e);
        return 1;
    }
    GetMovieBox(m, &r);
    OffsetRect(&r, -r.left, -r.top);
    printf("box %dx%d duration %ld scale %ld tracks %ld\n", r.right, r.bottom, (long)GetMovieDuration(m),
        (long)GetMovieTimeScale(m), (long)GetMovieTrackCount(m));
    {
        long i;
        for (i = 1; i <= GetMovieTrackCount(m); i++) {
            Track t = GetMovieIndTrack(m, i);
            Media md = GetTrackMedia(t);
            OSType ty;
            GetMediaHandlerDescription(md, &ty, 0, 0);
            printf("track %ld %.4s enabled %d\n", i, (char *)&ty, GetTrackEnabled(t));
        }
    }
    NewGWorld(&gw, 32, &r, 0, 0, 0);
    SetMovieGWorld(m, gw, 0);
    GoToBeginningOfMovie(m);
    StartMovie(m);
    t0 = now();
    while (now() - t0 < secs && !IsMovieDone(m)) {
        MoviesTask(m, 0);
        if (now() - last >= 0.5) {
            PixMapHandle pm = GetGWorldPixMap(gw);
            unsigned long sum = 0;
            int y, x;
            char *base;
            long rb;
            LockPixels(pm);
            base = GetPixBaseAddr(pm);
            rb = GetPixRowBytes(pm) & 0x3fff;
            for (y = 0; y < r.bottom; y += 7)
                for (x = 0; x < r.right * 4; x += 13) sum = sum * 31 + (unsigned char)base[y * rb + x];
            UnlockPixels(pm);
            printf("%.1f time %ld rate %.2f pic %08lx err %d\n", now() - t0, (long)GetMovieTime(m, 0),
                Fix2X(GetMovieRate(m)), sum, GetMoviesError());
            fflush(stdout);
            last = now();
        }
        usleep(5000);
    }
    printf("done %d after %.1f s\n", IsMovieDone(m), now() - t0);
    return 0;
}
