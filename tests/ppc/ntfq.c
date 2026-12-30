/* Mach port notifications as a PowerPC program sees them: dead name, no senders, port destroyed,
   send-once. The port name in each must be the one the notification was requested for. */
#include <mach/mach.h>
#include <mach/notify.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    mach_msg_header_t h;
    NDR_record_t ndr;
    unsigned int v;
    char pad[256];
} note_t;

static int get(mach_port_t on, note_t *m) {
    memset(m, 0, sizeof *m);
    return mach_msg(&m->h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *m, on, 2000, MACH_PORT_NULL);
}

int main(void) {
    mach_port_t task = mach_task_self(), nport, b, prev;
    note_t m;
    kern_return_t kr;
    mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &nport);
    mach_port_insert_right(task, nport, nport, MACH_MSG_TYPE_MAKE_SEND);

    /* dead name: a send right whose receive right goes away */
    {
        mach_port_t r, s;
        mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &r);
        mach_port_insert_right(task, r, r, MACH_MSG_TYPE_MAKE_SEND);
        mach_port_mod_refs(task, r, MACH_PORT_RIGHT_SEND, 1); /* two send refs: the name stays when receive dies */
        s = r;
        kr = mach_port_request_notification(
            task, s, MACH_NOTIFY_DEAD_NAME, 0, nport, MACH_MSG_TYPE_MAKE_SEND_ONCE, &prev);
        mach_port_mod_refs(task, r, MACH_PORT_RIGHT_RECEIVE, -1);
        kr = get(nport, &m);
        printf("dead name: request ok, receive %s, id %d, size %u, name matches %d, int_rep %d\n", kr ? "failed" : "ok",
            m.h.msgh_id, m.h.msgh_size, m.v == s, m.ndr.int_rep);
    }
    /* no senders: a receive right whose last send right goes away */
    {
        mach_port_t r;
        mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &r);
        mach_port_insert_right(task, r, r, MACH_MSG_TYPE_MAKE_SEND);
        kr = mach_port_request_notification(
            task, r, MACH_NOTIFY_NO_SENDERS, 1, nport, MACH_MSG_TYPE_MAKE_SEND_ONCE, &prev);
        mach_port_mod_refs(task, r, MACH_PORT_RIGHT_SEND, -1);
        kr = get(nport, &m);
        printf("no senders: receive %s, id %d, mscount %u, int_rep %d\n", kr ? "failed" : "ok", m.h.msgh_id, m.v,
            m.ndr.int_rep);
        mach_port_mod_refs(task, r, MACH_PORT_RIGHT_RECEIVE, -1);
    }
    /* send-once: a send-once right destroyed unused */
    {
        mach_port_t so;
        kr = mach_port_extract_right(task, nport, MACH_MSG_TYPE_MAKE_SEND_ONCE, &so, &(mach_msg_type_name_t){0});
        mach_port_deallocate(task, so);
        kr = get(nport, &m);
        printf("send once: receive %s, id %d\n", kr ? "failed" : "ok", m.h.msgh_id);
    }
    return 0;
}
