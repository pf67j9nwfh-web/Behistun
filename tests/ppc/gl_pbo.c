/* gl_pbo: pixel buffer objects (ARB_pixel_buffer_object) in an off-screen context: textures loaded from a buffer
   filled through glMapBuffer and glBufferSubData, at an offset, whole and in part; a luminance plane, as video
   players use; pixels read into a buffer; glGetTexImage into one; the bindings; client memory again after.
   Build (10.6): gcc -arch ppc -o gl_pbo gl_pbo.c -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#define W 64
#define H 64
static unsigned char rp[W * H * 4];

static void px(const char *tag, const unsigned char *b, int x, int y) {
    const unsigned char *p = b + ((size_t)y * W + x) * 4;
    printf("%-34s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]);
}

static void fill(unsigned char *p, int n, int r, int g, int b) {
    int i;
    for (i = 0; i < n; i++) {
        p[4 * i] = r;
        p[4 * i + 1] = g;
        p[4 * i + 2] = b;
        p[4 * i + 3] = 255;
    }
}

static void quad(int x, int y) {
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);
    glVertex2i(x, y);
    glTexCoord2f(1, 0);
    glVertex2i(x + 16, y);
    glTexCoord2f(1, 1);
    glVertex2i(x + 16, y + 16);
    glTexCoord2f(0, 1);
    glVertex2i(x, y + 16);
    glEnd();
}

static void tex(GLuint t) {
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

int main(void) {
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    CGLContextObj c = 0;
    unsigned char *buf = calloc(W * H, 4), part[16 * 16 * 4], *m;
    GLuint b[3], t[3];
    GLint v = -1;
    int i;
    CGLChoosePixelFormat(at, &pf, &n);
    if (!pf) {
        printf("no pixel format\n");
        return 1;
    }
    CGLCreateContext(pf, 0, &c);
    if (!c) {
        printf("no context\n");
        return 1;
    }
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
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    glGenBuffers(3, b);
    glGenTextures(3, t);

    /* a texture made from a mapped buffer, at offset 64 */
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, b[0]);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &v);
    printf("unpack binding            %d\n", v == (GLint)b[0]);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &v);
    printf("pack binding              %d\n", (int)v);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, 64 + 16 * 16 * 4, 0, GL_STREAM_DRAW);
    m = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
    printf("mapped                    %d\n", m != 0);
    if (m) {
        memset(m, 0x77, 64);
        fill(m + 64, 256, 255, 0, 0);
    }
    printf("unmapped                  %d\n", glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER));
    tex(t[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, (void *)64);
    quad(0, 0);
    /* its right half replaced through glBufferSubData; the first texels come from offset 0 (a null pointer) */
    fill(part, 256, 0, 255, 0);
    glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 0, sizeof part, part);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 0, 8, 16, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    quad(16, 0);
    /* a luminance plane */
    m = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
    if (m)
        for (i = 0; i < 256; i++) m[i] = i;
    glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    tex(t[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE8, 16, 16, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, 0);
    quad(32, 0);
    /* no buffer: client memory again */
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    fill(part, 256, 0, 0, 255);
    tex(t[2]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, part);
    quad(0, 16);

    /* read into a buffer, at offset 16 */
    glBindBuffer(GL_PIXEL_PACK_BUFFER, b[1]);
    glBufferData(GL_PIXEL_PACK_BUFFER, 16 + sizeof rp, 0, GL_STREAM_READ);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, (void *)16);
    m = glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
    if (m) {
        px("red from a mapped buffer", m + 16, 4, 4);
        px("left half after the update", m + 16, 18, 4);
        px("right half, green", m + 16, 28, 4);
        px("luminance 0x23", m + 16, 35, 2);
        px("luminance 0xff", m + 16, 47, 15);
        px("blue from client memory", m + 16, 4, 20);
        px("nothing drawn", m + 16, 40, 40);
    }
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    /* a texture read back into a buffer */
    tex(t[0]);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    memset(part, 0, sizeof part);
    glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, sizeof part, part);
    printf("glGetTexImage: left %02x%02x%02x right %02x%02x%02x\n", part[0], part[1], part[2], part[40], part[41],
        part[42]);
    glDeleteBuffers(3, b);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &v);
    printf("binding after the delete  %d\n", (int)v);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rp);
    px("read to client memory", rp, 4, 4);
    printf("error                     %x\n", glGetError());
    return 0;
}
