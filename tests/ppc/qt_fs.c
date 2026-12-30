/* qt_fs: what SimCity 4 does for its intro movies in full screen - a captured display with a
   CGLSetFullScreen context, and a QuickTime movie played into the port of a window the game never
   shows. Run on 10.6 (Rosetta) and under Behistun and look at the screen: whether the movie shows.
   qt_fs MOVIE [visible] [secs]
   Build (10.6): gcc -arch ppc -o qt_fs qt_fs.c -framework Carbon -framework QuickTime -framework OpenGL -framework
   ApplicationServices */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "Aspyr.mov";
    int visible = argc > 2 && !strcmp(argv[2], "visible"), secs = argc > 3 ? atoi(argv[3]) : 8, i;
    CGDirectDisplayID d = CGMainDisplayID();
    CGLPixelFormatAttribute at[] = {kCGLPFAFullScreen, kCGLPFADisplayMask, 0, kCGLPFADoubleBuffer, kCGLPFAColorSize,
        (CGLPixelFormatAttribute)32, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    CGLContextObj c = 0;
    Rect r;
    WindowRef win = 0;
    FSRef ref;
    FSSpec spec;
    short rf = 0, rid = 0;
    Movie m = 0;
    OSErr e;
    at[2] = (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(d);
    EnterMovies();
    SetRect(&r, 0, 0, 640, 480);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &win);
    if (visible) ShowWindow(win);
    printf("window %p visible %d\n", (void *)win, (int)IsWindowVisible(win));
    printf("capture %d\n", (int)CGDisplayCapture(d));
    printf("choose %d\n", (int)CGLChoosePixelFormat(at, &pf, &n));
    printf("create %d\n", (int)CGLCreateContext(pf, 0, &c));
    CGLSetCurrentContext(c);
    printf("full screen %d\n", (int)CGLSetFullScreen(c));
    glClearColor(0, 0.6f, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CGLFlushDrawable(c);
    glClearColor(0, 0.6f, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CGLFlushDrawable(c);
    e = FSPathMakeRef((const UInt8 *)path, &ref, 0);
    if (!e) e = FSGetCatalogInfo(&ref, kFSCatInfoNone, 0, 0, &spec, 0);
    if (!e) e = OpenMovieFile(&spec, &rf, fsRdPerm);
    if (!e) e = NewMovieFromFile(&m, rf, &rid, 0, newMovieActive, 0);
    printf("movie %d\n", (int)e);
    if (m) {
        Rect b;
        GetMovieBox(m, &b);
        SetMovieGWorld(m, GetWindowPort(win), 0);
        StartMovie(m);
        for (i = 0; i < secs * 50; i++) {
            MoviesTask(m, 0);
            if (IsMovieDone(m)) {
                GoToBeginningOfMovie(m);
                StartMovie(m);
            }
            usleep(20000);
        }
        DisposeMovie(m);
    }
    CGLSetCurrentContext(0);
    CGLClearDrawable(c);
    CGLDestroyContext(c);
    CGDisplayRelease(d);
    printf("done\n");
    return 0;
}
