/* nsglq: Cocoa OpenGL as Cocoa games and visualizers set it up - NSOpenGLPixelFormat with the usual attributes,
   an NSOpenGLContext, an NSOpenGLPixelBuffer as its target, a clear and a filled quad read back with
   glReadPixels, the context's parameters (swap interval) - and NSColorPanel's shared panel (color set / read back,
   not shown). Pixel values only; no window is put on screen.
   gcc -arch ppc -O1 -o nsglq nsglq.m -framework Cocoa -framework OpenGL */
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <stdio.h>

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute at[] = {NSOpenGLPFAPixelBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8,
        NSOpenGLPFADepthSize, 16, NSOpenGLPFAAccelerated, 0};
    NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:at];
    printf("pixel format %s\n", pf ? "yes" : "no");
    NSOpenGLContext *cx = pf ? [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil] : nil;
    printf("context %s\n", cx ? "yes" : "no");
    NSOpenGLPixelBuffer *pb = [[NSOpenGLPixelBuffer alloc] initWithTextureTarget:GL_TEXTURE_RECTANGLE_EXT
                                                           textureInternalFormat:GL_RGBA
                                                           textureMaxMipMapLevel:0
                                                                      pixelsWide:64
                                                                      pixelsHigh:64];
    printf("pixel buffer %s\n", pb ? "yes" : "no");
    if (cx && pb) {
        GLint v = 1;
        unsigned char px[4] = {0};
        [cx setPixelBuffer:pb cubeMapFace:0 mipMapLevel:0 currentVirtualScreen:[cx currentVirtualScreen]];
        [cx makeCurrentContext];
        [cx setValues:&v forParameter:NSOpenGLCPSwapInterval];
        v = -1;
        [cx getValues:&v forParameter:NSOpenGLCPSwapInterval];
        printf("swap interval back %d\n", (int)v);
        glViewport(0, 0, 64, 64);
        glClearColor(0.0f, 0.5f, 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        printf("clear pixel %d %d %d %d\n", px[0], px[1] > 120 && px[1] < 135 ? 128 : px[1], px[2], px[3]);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, 64, 0, 64, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glColor3f(1, 0, 0);
        glBegin(GL_QUADS);
        glVertex2f(16, 16);
        glVertex2f(48, 16);
        glVertex2f(48, 48);
        glVertex2f(16, 48);
        glEnd();
        glFinish();
        glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        printf("quad pixel %d %d %d\n", px[0], px[1], px[2]);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        printf("outside pixel %d %d %d\n", px[0], px[1] > 120 && px[1] < 135 ? 128 : px[1], px[2]);
        printf("GL error %d\n", (int)glGetError());
        [NSOpenGLContext clearCurrentContext];
    }
    {
        NSColorPanel *cp = [NSColorPanel sharedColorPanel];
        [cp setColor:[NSColor colorWithCalibratedRed:0.25 green:0.5 blue:0.75 alpha:1]];
        NSColor *c = [[cp color] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        printf("color panel %s, color back %.2f %.2f %.2f, visible %d\n", cp ? "yes" : "no", [c redComponent],
            [c greenComponent], [c blueComponent], [cp isVisible]);
    }
    printf("done\n");
    [p release];
    return 0;
}
