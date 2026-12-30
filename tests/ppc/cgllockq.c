/* cgllockq: eight threads take turns with one OpenGL context's lock (a fault in Behistun: two of them could wait for
   each other for ever, as in the Unity widget Crashdrive 3D).
   gcc -arch ppc -o cgllockq cgllockq.c -framework OpenGL */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static CGLContextObj g_ctx;
static int g_inside, g_two, g_turns;

static void *turns(void *arg) {
    int i;
    for (i = 0; i < 2000; i++) {
        CGLLockContext(g_ctx);
        if (g_inside++) g_two++;
        CGLSetCurrentContext(g_ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        CGLLockContext(g_ctx); /* (it can be taken twice) */
        CGLUnlockContext(g_ctx);
        CGLSetCurrentContext(0);
        g_turns++;
        g_inside--;
        CGLUnlockContext(g_ctx);
    }
    return 0;
}

int main(void) {
    CGLPixelFormatAttribute a[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj pf = 0;
    GLint n = 0;
    pthread_t t[8];
    int i;
    CGLChoosePixelFormat(a, &pf, &n);
    if (!pf || CGLCreateContext(pf, 0, &g_ctx)) return printf("no context\n"), 1;
    alarm(60); /* (ends the program if the threads hang) */
    for (i = 0; i < 8; i++) pthread_create(&t[i], 0, turns, 0);
    for (i = 0; i < 8; i++) pthread_join(t[i], 0);
    printf("turns %d, two at once %d\n", g_turns, g_two);
    return 0;
}
