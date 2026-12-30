/* CPSGetNextProcess has to come to its end as GetNextProcess does. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
extern long CPSGetNextProcess(void *);

int main(void) {
    ProcessSerialNumber p = {0, 0};
    int n = 0;
    long e;
    while (!(e = GetNextProcess(&p))) n++;
    printf("GetNextProcess: %d, end %ld\n", n, e);
    p.highLongOfPSN = p.lowLongOfPSN = 0;
    n = 0;
    while (n < 500 && !(e = CPSGetNextProcess(&p))) {
        if (n < 3) printf(" %lx.%lx\n", (long)p.highLongOfPSN, (long)p.lowLongOfPSN);
        n++;
    }
    printf("CPSGetNextProcess: %d, end %ld\n", n, e);
    return 0;
}
