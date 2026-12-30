/* gl_offscreen: OpenGL into the app's own memory with CGLSetOffScreen (what some apps use to
   render thumbnails and printing images), and glReadPixels from it.
   Build (10.6): gcc -arch ppc -o gl_offscreen gl_offscreen.c -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#define W 64
#define H 32

static void px(const char *tag, const unsigned char *p) {
    printf("%-28s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]);
}

int main(void) {
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    CGLContextObj c = 0;
    CGLError e;
    unsigned char *buf = calloc(W * H, 4), rp[W * 4];
    e = CGLChoosePixelFormat(at, &pf, &n);
    printf("choose pixel format       %d (%s)\n", e, pf ? "a format" : "none");
    if (!pf) return 1;
    e = CGLCreateContext(pf, 0, &c);
    printf("create context            %d\n", e);
    if (!c) return 1;
    e = CGLSetOffScreen(c, W, H, W * 4, buf);
    printf("set off screen            %d\n", e);
    {
        GLsizei w = 0, h = 0;
        GLint rb = 0;
        void *b = 0;
        e = CGLGetOffScreen(c, &w, &h, &rb, &b);
        printf("get off screen            %d %dx%d rowbytes %d same buffer %d\n", e, (int)w, (int)h, (int)rb, b == buf);
    }
    e = CGLSetCurrentContext(c);
    printf("set current               %d\n", e);
    glViewport(0, 0, W, H);
    glClearColor(1, 0, 0, 1); /* red */
    glClear(GL_COLOR_BUFFER_BIT);
    glColor4f(0, 1, 0, 1); /* green: the lower half */
    glBegin(GL_QUADS);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(1, 0);
    glVertex2f(-1, 0);
    glEnd();
    glColor4f(0, 0, 1, 1); /* blue: the left quarter of the upper half */
    glBegin(GL_QUADS);
    glVertex2f(-1, 0);
    glVertex2f(-0.5f, 0);
    glVertex2f(-0.5f, 1);
    glVertex2f(-1, 1);
    glEnd();
    glFinish();
    printf("gl error                  %#x\n", glGetError());
    px("buffer row 0, x 0", buf);
    px("buffer row 0, x 63", buf + (W - 1) * 4);
    px("buffer row 31, x 0", buf + (size_t)(H - 1) * W * 4);
    px("buffer row 31, x 63", buf + (size_t)(H - 1) * W * 4 + (W - 1) * 4);
    memset(rp, 0, sizeof rp);
    glReadPixels(0, 0, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, rp); /* GL's bottom row */
    px("readpixels y 0, x 0", rp);
    px("readpixels y 0, x 63", rp + (W - 1) * 4);
    glReadPixels(0, H - 1, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, rp);
    px("readpixels y 31, x 0", rp);
    px("readpixels y 31, x 63", rp + (W - 1) * 4);
    /* a second frame after changing only the clear colour */
    glClearColor(1, 1, 0, 1); /* yellow */
    glClear(GL_COLOR_BUFFER_BIT);
    glFlush();
    e = CGLFlushDrawable(c);
    printf("flush drawable            %d\n", e);
    px("second frame row 0, x 0", buf);
    CGLSetCurrentContext(0);
    CGLDestroyContext(c);
    CGLDestroyPixelFormat(pf);
    printf("done\n");
    return 0;
}
