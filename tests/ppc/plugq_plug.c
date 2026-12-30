/* plugq.plug: the plug-in plugq loads (an MH_BUNDLE). gcc -arch ppc -O1 -bundle -o plugq.plug plugq_plug.c -framework
 * CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
int plug_counter = 100;
static double scale = 2.5;
static void ctor(void) __attribute__((constructor));

static void ctor(void) {
    plug_counter += 1;
}

int plug_add(int a, int b) {
    return a + b + plug_counter;
}

double plug_scale(double x) {
    return x * scale;
}

const char *plug_name(void) {
    return "plugq plug-in";
}

typedef struct {
    int (*mul)(int, int);
    const char *(*tag)(void);
} plug_vt;

static int mul(int a, int b) {
    return a * b;
}

static const char *tag(void) {
    return "vtable";
}

static plug_vt vt = {mul, tag};

plug_vt *plug_table(void) {
    return &vt;
}

/* a callback into the host program */
int plug_call_back(int (*f)(int)) {
    return f(20) + f(1);
}
