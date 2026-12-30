/* stkq: linked with -stack_size (a __UNIXSTACK segment), the main thread has 32 MB of stack, as Python 3 asks 16 MB.
   stkq.sl.txt is written by hand: Snow Leopard's own Rosetta hangs on this program.
   Build (10.6): gcc -O0 -arch ppc -Wl,-stack_size,0x2000000 -o stkq stkq.c */
#include <stdio.h>
#include <string.h>

static int deep(int n) {
    volatile char b[4096];
    memset((void *)b, n, sizeof b);
    return n ? deep(n - 1) + (b[7] == (char)n) : 0;
}

int main(void) {
    printf("%d frames of 4 KB\n", deep(7000));
    return 0;
}
