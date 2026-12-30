/* dsq: libdispatch sources made and cancelled many times - Mach receive and dead-name (send) sources, data-add
   (EVFILT_USER), timers, read sources on pipes - and whether every cancel handler runs (CFMachPort's
   deallocation waits for them: Behistun's coreservicesd once hung there). Deterministic counts.
   gcc -arch ppc -O1 -o dsq dsq.c */
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <stdio.h>
#include <unistd.h>
#include <stdint.h>

static volatile int32_t g_cancel, g_event;

static void on_cancel(void *ctx) {
    __sync_fetch_and_add(&g_cancel, 1);
    dispatch_semaphore_signal((dispatch_semaphore_t)ctx);
}

static void on_event(void *ctx) {
    (void)ctx;
    __sync_fetch_and_add(&g_event, 1);
}

static int round_mach(dispatch_queue_t q, int n, int dead) {
    int i, lost = 0;
    for (i = 0; i < n; i++) {
        mach_port_t p;
        dispatch_source_t s;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
        mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND);
        s = dead ? dispatch_source_create(DISPATCH_SOURCE_TYPE_MACH_SEND, p, DISPATCH_MACH_SEND_DEAD, q)
                 : dispatch_source_create(DISPATCH_SOURCE_TYPE_MACH_RECV, p, 0, q);
        if (!s) {
            lost++;
            continue;
        }
        dispatch_set_context(s, sem);
        dispatch_source_set_event_handler_f(s, on_event);
        dispatch_source_set_cancel_handler_f(s, on_cancel);
        dispatch_resume(s);
        /* the right dies */
        if (dead && (i & 1)) mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
        dispatch_source_cancel(s);
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2000000000LL))) lost++;
        dispatch_release(s);
        dispatch_release(sem);
        if (!(dead && (i & 1))) mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
        mach_port_deallocate(mach_task_self(), p);
    }
    return lost;
}

static int round_other(dispatch_queue_t q, int n) {
    int i, lost = 0;
    for (i = 0; i < n; i++) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        dispatch_source_t s;
        int fds[2] = {-1, -1};
        switch (i % 3) {
        case 0: s = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, q); break;
        case 1:
            s = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
            dispatch_source_set_timer(s, dispatch_time(DISPATCH_TIME_NOW, 1000000), 1000000, 0);
            break;
        default:
            pipe(fds);
            s = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, fds[0], 0, q);
            break;
        }
        dispatch_set_context(s, sem);
        dispatch_source_set_event_handler_f(s, on_event);
        dispatch_source_set_cancel_handler_f(s, on_cancel);
        dispatch_resume(s);
        if (i % 3 == 0) dispatch_source_merge_data(s, 1);
        if (i % 3 == 2) write(fds[1], "x", 1);
        usleep(2000);
        dispatch_source_cancel(s);
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2000000000LL))) lost++;
        dispatch_release(s);
        dispatch_release(sem);
        if (fds[0] >= 0) {
            close(fds[0]);
            close(fds[1]);
        }
    }
    return lost;
}

int main(void) {
    dispatch_queue_t q = dispatch_queue_create("dsq", NULL);
    int a, b, c, d;
    a = round_mach(q, 150, 0);
    printf("mach receive sources: 150, cancel handlers missing %d\n", a);
    b = round_mach(q, 150, 1);
    printf("dead-name sources: 150, cancel handlers missing %d\n", b);
    c = round_other(q, 150);
    printf("data/timer/read sources: 150, cancel handlers missing %d\n", c);
    d = round_mach(dispatch_get_global_queue(0, 0), 100, 0);
    printf("mach receive sources on a global queue: 100, cancel handlers missing %d\n", d);
    {
        static int lost8[8];
        int i, tot = 0;
        static dispatch_queue_t qs[8];
        for (i = 0; i < 8; i++) qs[i] = dispatch_queue_create("dsq.par", NULL);
        dispatch_apply(
            8, dispatch_get_global_queue(0, 0), ^(size_t j) { lost8[j] = round_mach(qs[j], 40, (int)(j & 1)); });
        for (i = 0; i < 8; i++) {
            tot += lost8[i];
            dispatch_release(qs[i]);
        }
        printf("8 threads at once, 320 sources: cancel handlers missing %d\n", tot);
    }
    printf("cancel handlers run %d of 870\n", (int)g_cancel);
    printf("events seen: %s\n", g_event >= 50 ? "yes" : "no");
    return 0;
}
