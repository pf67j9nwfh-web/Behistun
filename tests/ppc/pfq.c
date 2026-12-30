/* pfq: how long a pixel format lives. A context keeps the one it was made with after the program has given it back
   (CoreVideo and QuickTime ask the context for it), and formats and contexts given back make room for new ones: 100 in a row.
   gcc -arch ppc -O1 -o pfq pfq.c -framework OpenGL */
#include <OpenGL/OpenGL.h>
#include <stdio.h>
int main(void) {
    CGLPixelFormatAttribute at[] = { kCGLPFAColorSize, 24, kCGLPFADepthSize, 16, kCGLPFADoubleBuffer, 0 };
    int i, made = 0, kept = 0, asked = 0;
    for (i = 0; i < 100; i++) {
        CGLPixelFormatObj pf = 0, got; CGLContextObj x = 0; GLint n = 0, v = 0;
        if (CGLChoosePixelFormat(at, &pf, &n) || !pf || CGLCreateContext(pf, 0, &x) || !x) break;
        made++;
        CGLReleasePixelFormat(pf);
        got = CGLGetPixelFormat(x);
        if (got) kept++;
        if (got && !CGLDescribePixelFormat(got, 0, kCGLPFADoubleBuffer, &v) && v) asked++;
        CGLReleaseContext(x);
    }
    printf("contexts made %d, format still there %d, and it answers %d\n", made, kept, asked);
    return 0;
}
