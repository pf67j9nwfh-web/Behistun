/* excports: set, get and swap Mach exception ports (task and thread) and print what comes back.
   Build (10.6): gcc -arch ppc -o excports excports.c
   Expected under ppcx: the registrations come back as set ("port ours"); types never set are
   reported with no port, as the kernel does. (10.6's Rosetta reports its own port instead.) */
#include <stdio.h>
#include <mach/mach.h>

static void show(const char *what, kern_return_t kr, mach_msg_type_number_t n, exception_mask_t *m, mach_port_t *p,
    exception_behavior_t *b, thread_state_flavor_t *f, mach_port_t mine) {
    mach_msg_type_number_t i;
    printf("%s: kr %d, %u entries\n", what, kr, n);
    for (i = 0; i < n; i++)
        printf("  mask %05x port %s behavior %x flavor %d\n", m[i],
            p[i] == mine ? "ours"
            : p[i]       ? "other"
                         : "none",
            b[i], f[i]);
}

int main(void) {
    mach_port_t port = MACH_PORT_NULL, port2 = MACH_PORT_NULL;
    exception_mask_t m[EXC_TYPES_COUNT];
    mach_port_t p[EXC_TYPES_COUNT];
    exception_behavior_t b[EXC_TYPES_COUNT];
    thread_state_flavor_t f[EXC_TYPES_COUNT];
    mach_msg_type_number_t n;
    kern_return_t kr;
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port2);
    mach_port_insert_right(mach_task_self(), port2, port2, MACH_MSG_TYPE_MAKE_SEND);
    kr = task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS | EXC_MASK_BAD_INSTRUCTION, port,
        EXCEPTION_STATE_IDENTITY, PPC_THREAD_STATE);
    printf("task_set_exception_ports: kr %d\n", kr);
    n = EXC_TYPES_COUNT;
    kr = task_get_exception_ports(
        mach_task_self(), EXC_MASK_BAD_ACCESS | EXC_MASK_BAD_INSTRUCTION | EXC_MASK_ARITHMETIC, m, &n, p, b, f);
    show("task_get_exception_ports", kr, n, m, p, b, f, port);
    n = EXC_TYPES_COUNT;
    kr = task_swap_exception_ports(
        mach_task_self(), EXC_MASK_BAD_ACCESS, port2, EXCEPTION_DEFAULT, PPC_THREAD_STATE, m, &n, p, b, f);
    show("task_swap_exception_ports (old)", kr, n, m, p, b, f, port);
    kr = thread_set_exception_ports(mach_thread_self(), EXC_MASK_ARITHMETIC, port, EXCEPTION_DEFAULT, PPC_THREAD_STATE);
    printf("thread_set_exception_ports: kr %d\n", kr);
    n = EXC_TYPES_COUNT;
    kr = thread_get_exception_ports(mach_thread_self(), EXC_MASK_ARITHMETIC, m, &n, p, b, f);
    show("thread_get_exception_ports", kr, n, m, p, b, f, port);
    return 0;
}
