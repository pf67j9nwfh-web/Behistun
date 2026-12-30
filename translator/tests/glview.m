/* glview: a Cocoa window with an NSOpenGLView, animated for a few seconds; prints the frame count.
   (ppcx Cocoa / CGL surface bring-up)
   Build (10.6): gcc -arch ppc -o glview glview.m -framework Cocoa -framework OpenGL */
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>

static int frames;
@interface V : NSOpenGLView
@end
@implementation V

- (void)drawRect:(NSRect)r {
    float a = frames * 0.05f;
    (void)r;
    [[self openGLContext] makeCurrentContext];
    glViewport(0, 0, (GLsizei)[self bounds].size.width, (GLsizei)[self bounds].size.height);
    glClearColor(0.3f, 0.1f, 0.1f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotatef(a * 57.3f, 0, 0, 1);
    glBegin(GL_QUADS);
    glColor3f(1, 1, 0);
    glVertex2f(-0.5f, -0.5f);
    glVertex2f(0.5f, -0.5f);
    glColor3f(0, 1, 1);
    glVertex2f(0.5f, 0.5f);
    glVertex2f(-0.5f, 0.5f);
    glEnd();
    [[self openGLContext] flushBuffer];
    if (frames == 0) {
        printf("first frame, renderer %s\n", (const char *)glGetString(GL_RENDERER));
        fflush(stdout);
    }
    frames++;
}

- (void)tick:(NSTimer *)t {
    (void)t;
    [self setNeedsDisplay:YES];
}

@end
@interface D : NSObject
@end
@implementation D

- (void)quit:(NSTimer *)t {
    (void)t;
    printf("frames %d\n", frames);
    fflush(stdout);
    exit(0);
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    double secs = argc > 1 ? atof(argv[1]) : 5;
    NSOpenGLPixelFormatAttribute at[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *pf;
    NSWindow *w;
    V *v;
    D *d = [[D alloc] init];
    [NSApplication sharedApplication];
    pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:at];
    printf("pixel format %s\n", pf ? "yes" : "no");
    fflush(stdout);
    w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 300, 200)
                                    styleMask:NSTitledWindowMask | NSClosableWindowMask
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    [w setTitle:@"ppcx NSOpenGLView"];
    v = [[V alloc] initWithFrame:NSMakeRect(0, 0, 300, 200) pixelFormat:pf];
    [w setContentView:v];
    [w makeKeyAndOrderFront:nil];
    printf("window shown\n");
    fflush(stdout);
    [NSTimer scheduledTimerWithTimeInterval:1.0 / 60 target:v selector:@selector(tick:) userInfo:nil repeats:YES];
    [NSTimer scheduledTimerWithTimeInterval:secs target:d selector:@selector(quit:) userInfo:nil repeats:NO];
    [NSApp run];
    [pool release];
    return 0;
}
