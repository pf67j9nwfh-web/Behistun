/* gl_texrect: a rectangle texture as Keynote's slideshow draws its slide - GL_TEXTURE_RECTANGLE_ARB, BGRA with
   UNSIGNED_INT_8_8_8_8_REV from the app's memory (client storage and a texture range), texture coordinates in
   pixels, GL_MODULATE with white, source-alpha blending - into an off-screen context; the pixels are read back.
   A second draw uses a plain GL_TEXTURE_2D with the same data, for comparison.
   Build (10.6): gcc -arch ppc -o gl_texrect gl_texrect.c -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#define W 64
#define H 64
#define TW 32
#define TH 16

static unsigned char rp[W * H * 4];

static void px(const char *tag, int x, int y) {
    const unsigned char *p = rp + ((size_t)y * W + x) * 4;
    printf("%-30s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]);
}

int main(void) {
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    CGLContextObj c = 0;
    unsigned char *buf = calloc(W * H, 4);
    unsigned int *img = (unsigned int *)valloc(TW * TH * 4); /* 0xAARRGGBB words, as CoreGraphics draws them */
    GLuint t[2];
    int x, y;
    for (y = 0; y < TH; y++)
        for (x = 0; x < TW; x++)
            img[y * TW + x] = x < TW / 2 ? 0xff2040c0u : 0xffc04020u; /* left half blue-ish, right half red-ish */
    CGLChoosePixelFormat(at, &pf, &n);
    if (!pf) {
        printf("no pixel format\n");
        return 1;
    }
    CGLCreateContext(pf, 0, &c);
    CGLSetOffScreen(c, W, H, W * 4, buf);
    CGLSetCurrentContext(c);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glGenTextures(2, t);
    /* 1. the rectangle texture, Keynote's way */
    glEnable(GL_TEXTURE_RECTANGLE_ARB);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t[0]);
    glTextureRangeAPPLE(GL_TEXTURE_RECTANGLE_ARB, TW * TH * 4, img);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_STORAGE_HINT_APPLE, GL_STORAGE_SHARED_APPLE);
    glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, GL_TRUE);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA8, TW, TH, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, img);
    glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, GL_FALSE);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS); /* the lower half of the window */
    glTexCoord2f(0, 0);
    glVertex2f(0, 0);
    glTexCoord2f(TW, 0);
    glVertex2f(W, 0);
    glTexCoord2f(TW, TH);
    glVertex2f(W, H / 2);
    glTexCoord2f(0, TH);
    glVertex2f(0, H / 2);
    glEnd();
    glDisable(GL_TEXTURE_RECTANGLE_ARB);
    /* 2. the same pixels in a 2D texture, normalized coordinates: the upper half */
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, TW, TH, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, img);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);
    glVertex2f(0, H / 2);
    glTexCoord2f(1, 0);
    glVertex2f(W, H / 2);
    glTexCoord2f(1, 1);
    glVertex2f(W, H);
    glTexCoord2f(0, 1);
    glVertex2f(0, H);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glFinish();
    printf("gl error                       %#x\n", glGetError());
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rp);
    px("rectangle, left (8, 16)", 8, 16);
    px("rectangle, right (56, 16)", 56, 16);
    px("2d, left (8, 48)", 8, 48);
    px("2d, right (56, 48)", 56, 48);
    CGLSetCurrentContext(0);
    CGLDestroyContext(c);
    CGLDestroyPixelFormat(pf);
    printf("done\n");
    return 0;
}
