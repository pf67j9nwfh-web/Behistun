/* pbuftest.c: a CGL pixel buffer as iWork's 3D charts use it (SFC3DOffscreenPBufferContext):
   context + pbuffer (RECTANGLE, RGBA), CGLSetPBuffer, draw a red quad, read it back, then texture
   another context from it with CGLTexImagePBuffer. Prints each step's result and glGetError.
   gcc -arch ppc -o pbuftest pbuftest.c -framework OpenGL */
#include <stdio.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glu.h>

static void err(const char *where) {
    GLenum e = glGetError();
    printf("  %s: glGetError %#x\n", where, e);
}

int main(void) {
    CGLPixelFormatAttribute at[] = {
        kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, kCGLPFADepthSize, 16, kCGLPFAPBuffer, 0};
    CGLPixelFormatObj pix = 0;
    GLint n = 0;
    CGLContextObj ctx = 0, ctx2 = 0;
    CGLPBufferObj pb = 0;
    CGLError e;
    unsigned char px[64 * 64 * 4];
    GLuint tex = 0;
    e = CGLChoosePixelFormat(at, &pix, &n);
    printf("CGLChoosePixelFormat -> %d (%p, %d)\n", e, (void *)pix, (int)n);
    e = CGLCreateContext(pix, 0, &ctx);
    printf("CGLCreateContext -> %d (%p)\n", e, (void *)ctx);
    e = CGLCreatePBuffer(64, 64, GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, 0, &pb);
    printf("CGLCreatePBuffer -> %d (%p)\n", e, (void *)pb);
    e = CGLSetPBuffer(ctx, pb, 0, 0, 0);
    printf("CGLSetPBuffer -> %d\n", e);
    e = CGLSetCurrentContext(ctx);
    printf("CGLSetCurrentContext -> %d, current %p\n", e, (void *)CGLGetCurrentContext());
    err("after make current");
    printf("  version %s\n  extension GL_APPLE_pixel_buffer: %d\n", (const char *)glGetString(GL_VERSION),
        (int)gluCheckExtension((const GLubyte *)"GL_APPLE_pixel_buffer", glGetString(GL_EXTENSIONS)));
    err("after glGetString");
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glBegin(GL_QUADS);
    glVertex2f(-0.5f, -0.5f);
    glVertex2f(0.5f, -0.5f);
    glVertex2f(0.5f, 0.5f);
    glVertex2f(-0.5f, 0.5f);
    glEnd();
    glFinish();
    err("after drawing");
    memset(px, 0, sizeof px);
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("  pbuffer centre rgba %d %d %d %d, corner %d %d %d %d\n", px[(32 * 64 + 32) * 4],
        px[(32 * 64 + 32) * 4 + 1], px[(32 * 64 + 32) * 4 + 2], px[(32 * 64 + 32) * 4 + 3], px[0], px[1], px[2], px[3]);
    err("after read");
    e = CGLCreateContext(pix, ctx, &ctx2);
    printf("CGLCreateContext (shared) -> %d\n", e);
    CGLSetCurrentContext(ctx2);
    err("ctx2 current");
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, tex);
    e = CGLTexImagePBuffer(ctx2, pb, GL_FRONT);
    printf("CGLTexImagePBuffer -> %d\n", e);
    err("after CGLTexImagePBuffer");
    CGLSetCurrentContext(0);
    CGLDestroyPBuffer(pb);
    CGLDestroyContext(ctx2);
    CGLDestroyContext(ctx);
    CGLDestroyPixelFormat(pix);
    printf("done\n");
    return 0;
}
