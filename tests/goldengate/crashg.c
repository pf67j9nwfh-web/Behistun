/* crashg N: a guest that dies: 1 store to page zero, 2 unmapped store, 3 tw trap, 4 illegal instruction, 5 abort */
#include <stdlib.h>
#include <signal.h>

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 1;
    if (n == 1) *(volatile int *)16 = 1;
    if (n == 2) *(volatile int *)0xe0000000 = 1;
    if (n == 3) __asm__ volatile("tw 31,0,0");
    if (n == 4) __asm__ volatile(".long 0");
    if (n == 5) abort();
    return 0;
}
