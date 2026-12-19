/* restfpq: libSystem functions that save f14-f31 out of line (saveFP / restFP) give them back.
   dispatch_source_set_timer's _dispatch_convert_nano2mach keeps a long double in f30/f31; the
   10.6 PowerPC libSystem's restFP stores instead of reloading, so the caller's f30/f31 came back
   changed unless the translator corrects it (Keynote's QuickTime export: black frames). */
#include <stdio.h>
#include <dispatch/dispatch.h>

static double run(dispatch_source_t ds, double v) {
    register double keep asm("f31") = v;
    register double keep2 asm("f30") = v * 2;
    asm volatile("" : "+f"(keep), "+f"(keep2));
    dispatch_source_set_timer(ds, dispatch_time(DISPATCH_TIME_NOW, 5000000000LL), 1000000000ULL, 0);
    asm volatile("" : "+f"(keep), "+f"(keep2));
    return keep + keep2;
}

int main(void) {
    dispatch_queue_t q = dispatch_queue_create("restfpq", 0);
    dispatch_source_t ds = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    double r;
    dispatch_source_set_event_handler_f(ds, (dispatch_function_t)0);
    r = run(ds, 1024.0);
    printf("f30+f31 after dispatch_source_set_timer: %g (want 3072)\n", r);
    r = run(ds, 7.5);
    printf("again: %g (want 22.5)\n", r);
    printf("long double: %La\n", (long double)0.1);
    return 0;
}
