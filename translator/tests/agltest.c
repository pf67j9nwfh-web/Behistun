/* agltest: OpenGL in a Carbon window through AGL (aglSetDrawable), double-buffered, animated for a few
   seconds; prints the frame count and a pixel read back from the window's GL buffer.
   (ppcx windowed GL bring-up)
   Build (10.6): gcc -arch ppc -o agltest agltest.c -framework Carbon -framework AGL -framework OpenGL */
#include <Carbon/Carbon.h>
#include <AGL/agl.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>

static AGLContext ctx;
static int frames;

static void frame(EventLoopTimerRef t, void *ud) {
    float a = frames * 0.05f;
    (void)t;
    (void)ud;
    aglSetCurrentContext(ctx);
    glViewport(0, 0, 320, 240);
    glClearColor(0.1f, 0.1f, 0.3f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotatef(a * 57.3f, 0, 0, 1);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0);
    glVertex2f(0, 0.8f);
    glColor3f(0, 1, 0);
    glVertex2f(-0.7f, -0.6f);
    glColor3f(0, 0, 1);
    glVertex2f(0.7f, -0.6f);
    glEnd();
    if (frames == 10) { /* the centre is inside the triangle at any angle */
        unsigned char px[4] = {0, 0, 0, 0};
        glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        printf("centre pixel %02x %02x %02x %02x (gl error %#x)\n", px[0], px[1], px[2], px[3], glGetError());
        fflush(stdout);
    }
    aglSwapBuffers(ctx);
    frames++;
}

static void quit(EventLoopTimerRef t, void *ud) {
    (void)t;
    (void)ud;
    QuitApplicationEventLoop();
}

int main(int argc, char **argv) {
    WindowRef w;
    Rect b = {100, 120, 340, 440};
    GLint at[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16, AGL_NONE};
    AGLPixelFormat pf;
    double secs = argc > 1 ? atof(argv[1]) : 5;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &b, &w);
    SetWindowTitleWithCFString(w, CFSTR("ppcx AGL"));
    ShowWindow(w);
    pf = aglChoosePixelFormat(0, 0, at);
    ctx = pf ? aglCreateContext(pf, 0) : 0;
    printf("pixel format %s, context %s\n", pf ? "yes" : "no", ctx ? "yes" : "no");
    fflush(stdout);
    if (!ctx) return 1;
    printf("set drawable %d\n", (int)aglSetDrawable(ctx, GetWindowPort(w)));
    fflush(stdout);
    aglSetCurrentContext(ctx);
    printf("renderer %s\n", (const char *)glGetString(GL_RENDERER));
    fflush(stdout);
    InstallEventLoopTimer(GetMainEventLoop(), 0, 1.0 / 60, NewEventLoopTimerUPP(frame), NULL, NULL);
    InstallEventLoopTimer(GetMainEventLoop(), secs, 0, NewEventLoopTimerUPP(quit), NULL, NULL);
    RunApplicationEventLoop();
    printf("frames %d\n", frames);
    aglSetDrawable(ctx, 0);
    aglDestroyContext(ctx);
    return 0;
}
