/* agl_offscreen: the AGL way to draw OpenGL into the app's own memory (aglSetOffScreen), as
   Carbon games and plug-ins do it.
   Build (10.6): gcc -arch ppc -o agl_offscreen agl_offscreen.c -framework AGL -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <AGL/agl.h>
#include <OpenGL/gl.h>

#define W 40
#define H 20

static void px(const char *tag, const unsigned char *p) { printf("%-28s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]); }

int main(void) {
    GLint at[] = { AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, 32, AGL_NONE };
    AGLPixelFormat pf = aglChoosePixelFormat(0, 0, at);
    AGLContext c;
    unsigned char *buf = calloc(W * H, 4);
    printf("choose pixel format       %s (error %d)\n", pf ? "a format" : "none", (int)aglGetError());
    if (!pf) return 1;
    c = aglCreateContext(pf, 0);
    printf("create context            %s (error %d)\n", c ? "a context" : "none", (int)aglGetError());
    if (!c) return 1;
    printf("set off screen            %d (error %d)\n", (int)aglSetOffScreen(c, W, H, W * 4, buf), (int)aglGetError());
    printf("set current               %d\n", (int)aglSetCurrentContext(c));
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 1, 1);                  /* blue */
    glClear(GL_COLOR_BUFFER_BIT);
    glColor4f(1, 1, 1, 1);                     /* white: the right half */
    glBegin(GL_QUADS); glVertex2f(0, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(0, 1); glEnd();
    glFinish();
    px("row 0, x 0", buf);
    px("row 0, x 39", buf + (W - 1) * 4);
    px("row 19, x 0", buf + (size_t)(H - 1) * W * 4);
    px("row 19, x 39", buf + (size_t)(H - 1) * W * 4 + (W - 1) * 4);
    aglSetCurrentContext(0);
    aglDestroyContext(c);
    aglDestroyPixelFormat(pf);
    printf("done\n");
    return 0;
}
