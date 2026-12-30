/* gl_vbo: vertex buffer objects (GL 1.5 / ARB_vertex_buffer_object) in an off-screen context:
   vertex and colour arrays in a buffer (interleaved floats and bytes), indices in an element buffer,
   a buffer filled through glMapBuffer, glBufferSubData, glGetBufferSubData, and a buffer mixed with a
   client-memory array. Each draw fills a known region; the pixels are read back.
   Build (10.6): gcc -arch ppc -o gl_vbo gl_vbo.c -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#define W 64
#define H 64

/* 12 bytes */
typedef struct {
    float x, y;
    unsigned char r, g, b, a;
} vtx;

static unsigned char rp[W * H * 4];

static void px(const char *tag, int x, int y) {
    const unsigned char *p = rp + ((size_t)y * W + x) * 4;
    printf("%-34s %02x %02x %02x %02x\n", tag, p[0], p[1], p[2], p[3]);
}

static void quad(vtx *v, float x0, float y0, float x1, float y1, unsigned char r, unsigned char g, unsigned char b) {
    float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    int i;
    for (i = 0; i < 4; i++) {
        v[i].x = xs[i];
        v[i].y = ys[i];
        v[i].r = r;
        v[i].g = g;
        v[i].b = b;
        v[i].a = 255;
    }
}

int main(void) {
    CGLPixelFormatAttribute at[] = {kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    CGLContextObj c = 0;
    unsigned char *buf = calloc(W * H, 4);
    GLuint b[4];
    vtx v[8], *m;
    GLint sz = 0;
    GLushort ind[6] = {0, 1, 2, 0, 2, 3};
    float back[4];
    GLboolean ok;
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
    glGenBuffers(4, b);
    printf("buffers named             %d\n", b[0] != 0 && b[1] != 0 && b[2] != 0 && b[3] != 0);

    /* 1. a buffer of two quads drawn with glDrawArrays: red at x 0-16, y 0-16; green at x 16-32, y 0-16 */
    quad(v, 0, 0, 16, 16, 255, 0, 0);
    quad(v + 4, 16, 0, 32, 16, 0, 255, 0);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STATIC_DRAW);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &sz);
    printf("buffer size               %d\n", (int)sz);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof(vtx), (const void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vtx), (const void *)8);
    glDrawArrays(GL_QUADS, 0, 8);

    /* 2. glBufferSubData changes the second quad to blue at x 32-48 (y 0-16); indices from an element buffer */
    quad(v + 4, 32, 0, 48, 16, 0, 0, 255);
    glBufferSubData(GL_ARRAY_BUFFER, 4 * sizeof(vtx), 4 * sizeof(vtx), v + 4);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof ind, ind, GL_STATIC_DRAW);
    glVertexPointer(2, GL_FLOAT, sizeof(vtx), (const void *)(4 * sizeof(vtx)));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vtx), (const void *)(4 * sizeof(vtx) + 8));
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    /* 3. glGetBufferSubData: the blue quad's first vertex back */
    memset(back, 0, sizeof back);
    glGetBufferSubData(GL_ARRAY_BUFFER, 4 * sizeof(vtx), 8, back);
    printf("get buffer sub data       %g %g\n", back[0], back[1]);

    /* 4. a buffer filled through glMapBuffer: yellow at x 0-16, y 16-32 */
    glBindBuffer(GL_ARRAY_BUFFER, b[2]);
    glBufferData(GL_ARRAY_BUFFER, 4 * sizeof(vtx), 0, GL_DYNAMIC_DRAW);
    m = (vtx *)glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY);
    printf("map buffer                %s\n", m ? "a pointer" : "null");
    if (m) quad(m, 0, 16, 16, 32, 255, 255, 0);
    ok = glUnmapBuffer(GL_ARRAY_BUFFER);
    printf("unmap buffer              %d\n", (int)ok);
    glVertexPointer(2, GL_FLOAT, sizeof(vtx), (const void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vtx), (const void *)8);
    glDrawArrays(GL_QUADS, 0, 4);
    /* read it back through a read-only map */
    m = (vtx *)glMapBuffer(GL_ARRAY_BUFFER, GL_READ_ONLY);
    printf("read map                  %s %g %g %d\n", m ? "a pointer" : "null", m ? m[2].x : -1.0, m ? m[2].y : -1.0,
        m ? m[2].g : -1);
    glUnmapBuffer(GL_ARRAY_BUFFER);

    /* 5. positions from a buffer (b[3], short integers), colours from the app's memory: magenta at x 16-32, y 16-32 */
    {
        static GLshort pos[8] = {16, 16, 32, 16, 32, 32, 16, 32};
        static unsigned char col[16] = {255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255, 255};
        glBindBuffer(GL_ARRAY_BUFFER, b[3]);
        glBufferData(GL_ARRAY_BUFFER, sizeof pos, pos, GL_STATIC_DRAW);
        glVertexPointer(2, GL_SHORT, 0, (const void *)0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glDrawArrays(GL_QUADS, 0, 4);
    }
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glFinish();
    printf("gl error                  %#x\n", glGetError());
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rp);
    px("red quad (8, 8)", 8, 8);
    px("green quad (24, 8)", 24, 8);
    px("blue quad (40, 8)", 40, 8);
    px("yellow, mapped (8, 24)", 8, 24);
    px("magenta, mixed (24, 24)", 24, 24);
    px("background (56, 56)", 56, 56);
    glDeleteBuffers(4, b);
    CGLSetCurrentContext(0);
    CGLDestroyContext(c);
    CGLDestroyPixelFormat(pf);
    printf("done\n");
    return 0;
}
