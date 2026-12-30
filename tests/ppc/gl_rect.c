/* gl_rect: Build-a-lot 2's way of drawing sprites - rectangle textures (texel coordinates) with client storage,
   a texture range and a shared storage hint, drawn as GL_QUADS with blending, into an AGL off-screen context.
   A second context sharing the first draws the same texture.
   Build (10.6): gcc -arch ppc -o gl_rect gl_rect.c -framework AGL -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <AGL/agl.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#define W 40
#define H 20

static void px(const char *tag, const unsigned char *p) {
    printf("%-28s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]);
}

static void draw(GLuint tex) {
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_RECTANGLE_EXT);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, tex);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS); /* the 4x2 texture over the right half */
    glTexCoord2f(0, 0);
    glVertex2f(20, 0);
    glTexCoord2f(4, 0);
    glVertex2f(40, 0);
    glTexCoord2f(4, 2);
    glVertex2f(40, 20);
    glTexCoord2f(0, 2);
    glVertex2f(20, 20);
    glEnd();
    glFinish();
}

int main(void) {
    GLint at[] = {AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, 32, AGL_NONE};
    AGLPixelFormat pf = aglChoosePixelFormat(0, 0, at);
    AGLContext c, c2;
    unsigned char *buf = calloc(W * H, 4), *buf2 = calloc(W * H, 4);
    unsigned char *tx = calloc(4 * 2, 4); /* RGBA bytes: left half red, right half green; alpha 255 */
    GLuint tex = 0;
    int i;
    if (!pf) {
        printf("no pixel format\n");
        return 1;
    }
    c = aglCreateContext(pf, 0);
    aglSetOffScreen(c, W, H, W * 4, buf);
    aglSetCurrentContext(c);
    for (i = 0; i < 8; i++) {
        int x = i % 4;
        tx[4 * i] = x < 2 ? 255 : 0;
        tx[4 * i + 1] = x < 2 ? 0 : 255;
        tx[4 * i + 2] = 0;
        tx[4 * i + 3] = 255;
    }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, tex);
    glTextureRangeAPPLE(GL_TEXTURE_RECTANGLE_EXT, 4 * 2 * 4, tx);
    glTexParameteri(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_STORAGE_HINT_APPLE, GL_STORAGE_SHARED_APPLE);
    glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, GL_TRUE);
    glTexParameteri(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_RECTANGLE_EXT, 0, GL_RGBA, 4, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, tx);
    draw(tex);
    printf("error                     %#x\n", (unsigned)glGetError());
    px("left (clear)", buf + (10 * W + 5) * 4);
    px("right, red texels", buf + (10 * W + 24) * 4);
    px("right, green texels", buf + (10 * W + 36) * 4);
    c2 = aglCreateContext(pf, c);
    aglSetOffScreen(c2, W, H, W * 4, buf2);
    aglSetCurrentContext(c2);
    draw(tex);
    px("shared: red texels", buf2 + (10 * W + 24) * 4);
    px("shared: green texels", buf2 + (10 * W + 36) * 4);
    aglSetCurrentContext(0);
    aglDestroyContext(c2);
    aglDestroyContext(c);
    aglDestroyPixelFormat(pf);
    printf("done\n");
    return 0;
}
