/* nsglctx: [NSOpenGLContext currentContext] is the context made current, and none after clearCurrentContext (64-bit:
   the pointer AppKit keeps in the CGL context came back cut to 32 bits). Build (10.6): gcc -arch ppc -o nsglctx
   nsglctx.m -framework Cocoa -framework OpenGL */
#import <Cocoa/Cocoa.h>

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute at[] = {NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:at];
    NSOpenGLContext *a = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil],
                    *b = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:a];
    printf("contexts %d\n", a && b);
    printf("none yet %d\n", [NSOpenGLContext currentContext] == nil);
    [a makeCurrentContext];
    printf("first    %d\n", [NSOpenGLContext currentContext] == a);
    [b makeCurrentContext];
    printf("second   %d\n", [NSOpenGLContext currentContext] == b);
    [NSOpenGLContext clearCurrentContext];
    printf("cleared  %d\n", [NSOpenGLContext currentContext] == nil);
    [p release];
    return 0;
}
