/* fontping SERVICE [ms]: send a message with an unknown id to a Mach service and wait for the
   MIG "bad id" reply; prints the round trip or "timeout". */
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

/* Sends the font server a message and says how long the answer took (1: none in time, 2: no such service). */
int main(int argc, char **argv) {
    const char *svc = argc > 1 ? argv[1] : "com.behistun.ppc.FontServer";
    int ms = argc > 2 ? atoi(argv[2]) : 3000;
    mach_port_t sp, rp;
    if (bootstrap_look_up(bootstrap_port, svc, &sp)) {
        printf("no service\n");
        return 2;
    }
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rp);

    struct {
        mach_msg_header_t h;
    } m = {0};

    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    m.h.msgh_size = sizeof m;
    m.h.msgh_remote_port = sp;
    m.h.msgh_local_port = rp;
    m.h.msgh_id = 0x7a7a7a;
    struct timeval a, b;
    gettimeofday(&a, 0);
    kern_return_t kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, 0, ms, 0);
    if (kr) {
        printf("send %x\n", kr);
        return 3;
    }

    struct {
        mach_msg_header_t h;
        char pad[256];
    } r;

    kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof r, rp, ms, 0);
    gettimeofday(&b, 0);
    if (kr == MACH_RCV_TIMED_OUT) {
        printf("timeout\n");
        return 1;
    }
    printf("reply id %d (%d bytes) in %.1f ms\n", r.h.msgh_id, r.h.msgh_size,
        (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_usec - a.tv_usec) / 1e3);
    return 0;
}
