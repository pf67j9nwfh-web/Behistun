/* qt_aglfs: SimCity 4's full-screen intro movie path - a document window as big as the display,
   never shown; aglSetFullScreen on a context of its own (cleared green); a QuickTime movie played into
   the hidden window's port. On 10.6 SimCity 4's movie shows over the full-screen picture. After 4 s
   this lists the GL surfaces on the process's windows (from inside, where CGS answers).
   qt_aglfs MOVIE [secs] [small|drawable [X,Y]]   (X,Y: the movie box moved by that much)
     (small: a 640x480 window instead of one as big as the
   display; drawable: the movie into aglGetDrawable's port, as SimCity 4 does - MacDisplay::GetMainPort
   returns the current context's port, which CreateScreenContext set from aglGetDrawable in full screen)
   Build (10.6): gcc -arch ppc -o qt_aglfs qt_aglfs.c -framework Carbon -framework QuickTime -framework AGL -framework
   OpenGL -framework ApplicationServices */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <AGL/agl.h>
#include <OpenGL/gl.h>

typedef int CGSConnectionID;
extern CGSConnectionID _CGSDefaultConnection(void);
extern CGError CGSGetSurfaceCount(CGSConnectionID, int, int *);
extern CGError CGSGetSurfaceList(CGSConnectionID, int, int, int *, int *);
extern CGError CGSGetSurfaceBounds(CGSConnectionID, int, int, CGRect *);
extern CGError CGSGetOnScreenWindowCount(CGSConnectionID, CGSConnectionID, int *);
extern CGError CGSGetWindowList(CGSConnectionID, CGSConnectionID, int, int *, int *);
extern CGError CGSGetWindowLevel(CGSConnectionID, int, int *);
extern CGError CGSGetScreenRectForWindow(CGSConnectionID, int, CGRect *);

static void list_surfaces(void) {
    CGSConnectionID c = _CGSDefaultConnection();
    int w[64], n = 0, i, j;
    CGSGetWindowList(c, c, 64, w, &n);
    for (i = 0; i < n; i++) {
        int s[16], m = 0, lv = 0;
        CGRect r = CGRectZero;
        CGSGetWindowLevel(c, w[i], &lv);
        CGSGetScreenRectForWindow(c, w[i], &r);
        CGSGetSurfaceList(c, w[i], 16, s, &m);
        printf("window %d level %d at %.0f,%.0f %.0fx%.0f: %d surface(s)\n", w[i], lv, r.origin.x, r.origin.y,
            r.size.width, r.size.height, m);
        for (j = 0; j < m; j++) {
            CGRect b = CGRectZero;
            CGSGetSurfaceBounds(c, w[i], s[j], &b);
            printf("  surface %d at %.0f,%.0f %.0fx%.0f\n", s[j], b.origin.x, b.origin.y, b.size.width, b.size.height);
        }
    }
    fflush(stdout);
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "Aspyr.mov";
    int secs = argc > 2 ? atoi(argv[2]) : 8, small = argc > 3 && !strcmp(argv[3], "small"),
        drawable = argc > 3 && !strcmp(argv[3], "drawable"), i;
    GLint at[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_FULLSCREEN, AGL_PIXEL_SIZE, 32, AGL_NONE};
    CGRect db = CGDisplayBounds(CGMainDisplayID());
    AGLPixelFormat pf;
    AGLContext ctx;
    Rect r;
    WindowRef win = 0;
    FSRef ref;
    FSSpec spec;
    short rf = 0, rid = 0;
    Movie m = 0;
    OSErr e;
    EnterMovies();
    if (small)
        SetRect(&r, 0, 22, 640, 502);
    else
        SetRect(&r, 0, 22, (short)db.size.width, (short)db.size.height + 22);
    CreateNewWindow(kDocumentWindowClass, kWindowNoAttributes, &r, &win);
    printf("window %p visible %d\n", (void *)win, (int)IsWindowVisible(win));
    {
        GDHandle gd = GetMainDevice();
        pf = aglChoosePixelFormat(&gd, 1, at);
    }
    ctx = pf ? aglCreateContext(pf, 0) : 0;
    printf("pixel format %p context %p\n", (void *)pf, (void *)ctx);
    if (!ctx) return 1;
    aglSetCurrentContext(ctx);
    printf("full screen %d\n", (int)aglSetFullScreen(ctx, 0, 0, 0, 0));
    for (i = 0; i < 2; i++) {
        glClearColor(0, 0.6f, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        aglSwapBuffers(ctx);
    }
    e = FSPathMakeRef((const UInt8 *)path, &ref, 0);
    if (!e) e = FSGetCatalogInfo(&ref, kFSCatInfoNone, 0, 0, &spec, 0);
    if (!e) e = OpenMovieFile(&spec, &rf, fsRdPerm);
    if (!e) e = NewMovieFromFile(&m, rf, &rid, 0, newMovieActive, 0);
    printf("movie %d\n", (int)e);
    fflush(stdout);
    if (m) {
        Rect b;
        GetMovieBox(m, &b);
        AGLDrawable dr = aglGetDrawable(ctx);
        WindowRef dw = dr ? GetWindowFromPort(dr) : 0;
        Rect pb = {0, 0, 0, 0};
        if (dr) GetPortBounds(dr, &pb);
        printf("aglGetDrawable %p (window %p, CGS window %d, port %d,%d %dx%d)\n", (void *)dr, (void *)dw,
            dw ? (int)GetNativeWindowFromWindowRef(dw) : 0, pb.left, pb.top, pb.right - pb.left, pb.bottom - pb.top);
        fflush(stdout);
        SetMovieGWorld(m, drawable && dr ? dr : GetWindowPort(win), 0);
        if (argc > 4) {
            int ox = 0, oy = 0;
            sscanf(argv[4], "%d,%d", &ox, &oy);
            OffsetRect(&b, ox, oy);
            SetMovieBox(m, &b);
            printf("movie box %d,%d %dx%d\n", b.left, b.top, b.right - b.left, b.bottom - b.top);
            fflush(stdout);
        }
        StartMovie(m);
        for (i = 0; i < secs * 50; i++) {
            MoviesTask(m, 0);
            if (IsMovieDone(m)) {
                GoToBeginningOfMovie(m);
                StartMovie(m);
            }
            if (i == 200) list_surfaces();
            usleep(20000);
        }
        DisposeMovie(m);
    }
    aglSetCurrentContext(0);
    aglSetDrawable(ctx, 0);
    aglDestroyContext(ctx);
    printf("done\n");
    return 0;
}
