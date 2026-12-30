/* sinprobe: libm results for a few arguments (ppcx vs SL Rosetta) */
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    volatile double x = argc > 1 ? atof(argv[1]) : 10.0;
    printf("sin(%g) = %.17g\n", x, sin(x));
    return 0;
}
