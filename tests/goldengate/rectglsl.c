/* rectglsl.c (from rectt.c): a GLSL program sampling a GL_TEXTURE_RECTANGLE_ARB texture with texture2DRect, the texture
   bound on unit 1 and not enabled (Keynote's effects). Was: Build-a-lot 2's sprites on gl4es/ANGLE:
   GL_TEXTURE_RECTANGLE_ARB textures (texture coordinates in texels), BGRA / UNSIGNED_INT_8_8_8_8_REV data, client
   storage hints. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int GLenum;
typedef float GLfloat;
typedef int GLint;
typedef unsigned int GLuint;
extern void *gl4es_glXGetProcAddress(const char *);
extern void set_getprocaddress(void *(*)(const char *));
extern void set_getmainfbsize(void (*)(int *, int *));
extern void initialize_gl4es(void);

static void fbsize(int *w, int *h) {
    *w = 640;
    *h = 480;
}

static void dbgcb(unsigned s, unsigned t, unsigned id, unsigned sev, int len, const char *m, const void *u) {
    printf("[angle] %s\n", m);
}

#define P(name) ((void (*)())gl4es_glXGetProcAddress(#name))

int main(int argc, char **argv) {
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLint da[] = {0x3203, 0x3489, EGL_NONE}, ma, mi, n;
    EGLDisplay d = gpd(0x3202, EGL_DEFAULT_DISPLAY, da);
    eglInitialize(d, &ma, &mi);
    EGLint ca[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_SURFACE_TYPE,
        EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLConfig c;
    eglChooseConfig(d, ca, &c, 1, &n);
    EGLint pa[] = {EGL_WIDTH, 640, EGL_HEIGHT, 480, EGL_NONE}, cx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(d, c, pa);
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, cx);
    eglMakeCurrent(d, s, s, x);
    {
        void (*cb)(void *, const void *) = (void *)eglGetProcAddress("glDebugMessageCallbackKHR");
        void (*en)(unsigned) = (void *)eglGetProcAddress("glEnable");
        if (cb) {
            en(0x92E0);
            en(0x8242);
            cb((void *)dbgcb, 0);
        }
    }
    set_getprocaddress((void *(*)(const char *))eglGetProcAddress);
    set_getmainfbsize(fbsize);
    initialize_gl4es();
    void (*Viewport)(int, int, int, int) = (void *)P(glViewport), (*MatrixMode)(GLenum) = (void *)P(glMatrixMode),
                                    (*LoadIdentity)(void) = (void *)P(glLoadIdentity);
    void (*Ortho)(double, double, double, double, double, double) = (void *)P(glOrtho),
                                                          (*Enable)(GLenum) = (void *)P(glEnable),
                                                          (*Clear)(GLenum) = (void *)P(glClear);
    void (*Gen)(int, GLuint *) = (void *)P(glGenTextures), (*Bind)(GLenum, GLuint) = (void *)P(glBindTexture),
                            (*TP)(GLenum, GLenum, GLint) = (void *)P(glTexParameteri);
    void (*PS)(GLenum, GLint) = (void *)P(glPixelStorei),
                       (*TI)(GLenum, int, int, int, int, int, GLenum, GLenum, const void *) = (void *)P(glTexImage2D);
    void (*Begin)(GLenum) = (void *)P(glBegin), (*End)(void) = (void *)P(glEnd),
         (*TC)(float, float) = (void *)P(glTexCoord2f), (*V)(float, float) = (void *)P(glVertex2f);
    void (*C4)(float, float, float, float) = (void *)P(glColor4f),
                                    (*RP)(int, int, int, int, GLenum, GLenum, void *) = (void *)P(glReadPixels),
                                    (*Fin)(void) = (void *)P(glFinish);
    GLenum (*GE)(void) = (void *)P(glGetError);
    void (*TR)(GLenum, int, const void *) = (void *)P(glTextureRangeAPPLE);
    Viewport(0, 0, 640, 480);
    MatrixMode(0x1701);
    LoadIdentity();
    Ortho(0, 640, 0, 480, -1, 1);
    MatrixMode(0x1700);
    LoadIdentity();
    /* 64x32 BGRA texture: left half red, right half blue (UNSIGNED_INT_8_8_8_8_REV: B G R A bytes on little-endian) */
    unsigned char *img = malloc(64 * 32 * 4);
    int i;
    for (i = 0; i < 64 * 32; i++) {
        int left = (i % 64) < 32;
        img[i * 4] = left ? 0 : 255;
        img[i * 4 + 1] = 0;
        img[i * 4 + 2] = left ? 255 : 0;
        img[i * 4 + 3] = 255;
    }
    GLuint t;
    Gen(1, &t);
    Bind(0x84F5, t);
    if (TR)
        TR(0x84F5, 0, 0);
    else
        printf("no glTextureRangeAPPLE\n");
    TP(0x84F5, 0x85BC, 0x85BF); /* STORAGE_HINT: SHARED */
    PS(0x85B2, 1); /* UNPACK_CLIENT_STORAGE */
    TP(0x84F5, 0x2801, 0x2600);
    TP(0x84F5, 0x2800, 0x2600);
    TP(0x84F5, 0x2802, 0x812F);
    TP(0x84F5, 0x2803, 0x812F);
    TI(0x84F5, 0, 0x1908, 64, 32, 0, 0x80E1, 0x8367, img);
    printf("teximage err %#x\n", GE());
    /* move the texture to unit 1, a 2D texture of another colour on unit 1's 2D slot (must not be sampled) */
    void (*AT)(GLenum) = (void *)P(glActiveTexture);
    AT(0x84C1);
    Bind(0x84F5, t);
    {
        GLuint t2;
        unsigned char g[4] = {0, 255, 0, 255};
        Gen(1, &t2);
        Bind(0x0DE1, t2);
        TP(0x0DE1, 0x2801, 0x2600);
        TI(0x0DE1, 0, 0x1908, 1, 1, 0, 0x1908, 0x1401, g);
    }
    AT(0x84C0);
    unsigned (*CS)(unsigned) = (void *)P(glCreateShaderObjectARB), (*CP)(void) = (void *)P(glCreateProgramObjectARB);
    void (*SS)(unsigned, int, const char **, const int *) = (void *)P(glShaderSourceARB),
                                                       (*CC)(unsigned) = (void *)P(glCompileShaderARB);
    void (*AO)(unsigned, unsigned) = (void *)P(glAttachObjectARB), (*LP)(unsigned) = (void *)P(glLinkProgramARB),
                         (*UP)(unsigned) = (void *)P(glUseProgramObjectARB);
    int (*UL)(unsigned, const char *) = (void *)P(glGetUniformLocationARB);
    void (*U1)(int, int) = (void *)P(glUniform1iARB);
    void (*GI)(unsigned, unsigned, int *) = (void *)P(glGetObjectParameterivARB);
    void (*IL)(unsigned, int, int *, char *) = (void *)P(glGetInfoLogARB);
    const char *vs =
        "void main() { gl_TexCoord[0] = gl_MultiTexCoord0; gl_FrontColor = gl_Color; gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; }";
    const char *fs =
        "#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect Texture;\nvoid main() { gl_FragColor = texture2DRect(Texture, gl_TexCoord[0].st) * gl_Color; }";
    unsigned v = CS(0x8B31), f = CS(0x8B30), pr = CP();
    int ok;
    char lg[2048];
    SS(v, 1, &vs, 0);
    CC(v);
    SS(f, 1, &fs, 0);
    CC(f);
    GI(f, 0x8B81, &ok);
    IL(f, sizeof lg, 0, lg);
    printf("frag compile %d %s\n", ok, lg);
    AO(pr, v);
    AO(pr, f);
    LP(pr);
    GI(pr, 0x8B82, &ok);
    printf("link %d\n", ok);
    UP(pr);
    U1(UL(pr, "Texture"), 1);
    Clear(0x4000);
    C4(1, 1, 1, 1);
    Begin(7);
    TC(0, 0);
    V(100, 100);
    TC(64, 0);
    V(228, 100);
    TC(64, 32);
    V(228, 164);
    TC(0, 32);
    V(100, 164);
    End();
    printf("draw err %#x\n", GE());
    Fin();
    unsigned char p1[4], p2[4];
    RP(120, 130, 1, 1, 0x1908, 0x1401, p1);
    RP(210, 130, 1, 1, 0x1908, 0x1401, p2);
    printf("left %d %d %d (want red), right %d %d %d (want blue)\n", p1[0], p1[1], p1[2], p2[0], p2[1], p2[2]);
    return 0;
}
