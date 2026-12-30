/* glrect2: draws a rectangle texture (as QuickTime-to-GL film players do: one context per film, texture
   coordinates in pixels, TexEnv REPLACE) in several contexts one after another, each into its own offscreen
   buffer, and prints the pixel at the centre. Each line should show the texture's colour.
   Build (Snow Leopard): gcc -arch ppc -o glrect2 glrect2.c -framework OpenGL */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
static CGLContextObj g_cx;
static int g_tw, g_th, g_W = 1024, g_H = 768;
static volatile int g_stop;

static void *busy(void *a) { /* another thread drawing in its own context the whole time (a game's main loop) */
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, 32, 0};
    CGLPixelFormatObj pf;
    GLint n;
    CGLContextObj cx;
    static unsigned char fb[64 * 64 * 4];
    CGLChoosePixelFormat(at, &pf, &n);
    CGLCreateContext(pf, 0, &cx);
    CGLSetCurrentContext(cx);
    CGLSetOffScreen(cx, 64, 64, 256, fb);
    while (!g_stop) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
        glVertex2f(0, 0);
        glVertex2f(1, 0);
        glVertex2f(0, 1);
        glEnd();
        glFlush();
    }
    CGLSetCurrentContext(0);
    return 0;
}

static void *drawer(void *a) {
    CGLSetCurrentContext(g_cx);
    glEnable(GL_TEXTURE_RECTANGLE_EXT);
    glColor4f(0, 1, 0, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);
    glVertex2f(0, 0);
    glTexCoord2f(g_tw, 0);
    glVertex2f(g_W, 0);
    glTexCoord2f(g_tw, g_th);
    glVertex2f(g_W, g_H);
    glTexCoord2f(0, g_th);
    glVertex2f(0, g_H);
    glEnd();
    glFinishObjectAPPLE(GL_TEXTURE, 1);
    CGLSetCurrentContext(0);
    return 0;
}

static void one(int k, int tw, int th, unsigned char r, unsigned char g, unsigned char b, int ycbcr) {
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, 32, 0};
    CGLPixelFormatObj pf;
    GLint npf;
    CGLContextObj cx;
    int W = 1024, H = 768, i;
    GLuint tex;
    unsigned char *fb = calloc(W * H, 4), *tx = malloc(tw * th * 4), px[4];
    if (CGLChoosePixelFormat(at, &pf, &npf) || !pf) {
        printf("%d: no pixel format\n", k);
        return;
    }
    CGLCreateContext(pf, 0, &cx);
    CGLDestroyPixelFormat(pf);
    CGLSetCurrentContext(cx);
    CGLSetOffScreen(cx, W, H, W * 4, fb);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, tex);
    glTexParameterf(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_MAX_ANISOTROPY_EXT, 1.0f);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    if (ycbcr) { /* Y Cb Y Cr as UNSIGNED_SHORT_8_8_APPLE on PowerPC: Y 235 Cb 128 Cr 128 = white */
        for (i = 0; i < tw * th / 2; i++) {
            tx[4 * i] = 235;
            tx[4 * i + 1] = 128;
            tx[4 * i + 2] = 235;
            tx[4 * i + 3] = 128;
        }
        glTexImage2D(
            GL_TEXTURE_RECTANGLE_EXT, 0, GL_RGBA, tw, th, 0, GL_YCBCR_422_APPLE, GL_UNSIGNED_SHORT_8_8_APPLE, tx);
    } else {
        for (i = 0; i < tw * th; i++) {
            tx[4 * i] = r;
            tx[4 * i + 1] = g;
            tx[4 * i + 2] = b;
            tx[4 * i + 3] = 255;
        }
        glTexImage2D(GL_TEXTURE_RECTANGLE_EXT, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, tx);
    }
    if (getenv("THREAD")) {
        pthread_t t;
        g_cx = cx;
        g_tw = tw;
        g_th = th;
        CGLSetCurrentContext(0);
        pthread_create(&t, 0, drawer, 0);
        pthread_join(t, 0);
        CGLSetCurrentContext(cx);
    } else {
        glEnable(GL_TEXTURE_RECTANGLE_EXT);
        glColor4f(0, 1, 0, 1);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0);
        glVertex2f(0, 0);
        glTexCoord2f(tw, 0);
        glVertex2f(W, 0);
        glTexCoord2f(tw, th);
        glVertex2f(W, H);
        glTexCoord2f(0, th);
        glVertex2f(0, H);
        glEnd();
    }
    glFinish();
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("%d: %dx%d %s texture -> centre %02x%02x%02x%02x, err %#x\n", k, tw, th, ycbcr ? "YCbCr" : "RGBA", px[0],
        px[1], px[2], px[3], glGetError());
    CGLSetCurrentContext(0);
    CGLDestroyContext(cx);
    free(fb);
    free(tx);
}

int main(void) {
    pthread_t bt;
    if (getenv("BUSY")) pthread_create(&bt, 0, busy, 0);
    one(1, 1024, 768, 255, 0, 0, 0);
    one(2, 640, 480, 255, 0, 0, 0);
    one(3, 640, 480, 0, 255, 255, 0);
    one(4, 1024, 768, 0, 0, 0, 1);
    one(5, 640, 480, 0, 0, 0, 1);
    one(6, 640, 480, 0, 0, 0, 1);
    g_stop = 1;
    if (getenv("BUSY")) pthread_join(bt, 0);
    return 0;
}
