/* wqdep: work items that wait for each other. Each round queues, back to back, a block on a global queue that
   waits until a block on a serial queue has run, and that block - as CFMachPort's deallocation waits for its
   dispatch source's cancel handler. 10.6's kernel work queue starts another thread when a worker blocks; a pool
   that gave the second item no thread stopped for good (coreservicesd and AppleSpell, after hours). Prints how
   many rounds finished in time. Behistun test (gcc -arch ppc). */
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 2000, i, ok = 0;
    dispatch_queue_t serial = dispatch_queue_create("wqdep.serial", 0);
    dispatch_queue_t global = dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0);
    /* a dispatch source keeps libdispatch's manager on a worker thread for good, as in a server (the stuck
       coreservicesd and AppleSpell had that worker and one other) */
    dispatch_source_t tick = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, serial);
    dispatch_source_set_timer(
        tick, dispatch_time(DISPATCH_TIME_NOW, 3600ull * NSEC_PER_SEC), 3600ull * NSEC_PER_SEC, 0);
    dispatch_source_set_event_handler(tick, ^{});
    dispatch_resume(tick);
    for (i = 0; i < rounds; i++) {
        dispatch_semaphore_t inner = dispatch_semaphore_create(0), done = dispatch_semaphore_create(0);
        dispatch_async(global, ^{
          dispatch_semaphore_wait(inner, DISPATCH_TIME_FOREVER);
          dispatch_semaphore_signal(done);
        });
        dispatch_async(serial, ^{ dispatch_semaphore_signal(inner); });
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5ull * NSEC_PER_SEC))) {
            printf("round %d: stuck\n", i);
            break;
        }
        ok++;
        dispatch_release(inner);
        dispatch_release(done);
    }
    printf("%d of %d rounds\n", ok, rounds);
    return ok == rounds ? 0 : 1;
}
