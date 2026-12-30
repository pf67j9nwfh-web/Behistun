/* machq: Mach calls programs make directly - semaphores, a message with out-of-line memory and a port right
   between threads, task_info / thread_info / task_threads, host_statistics, vm_allocate / vm_protect / vm_region /
   vm_read / vm_copy, mach_absolute_time, clock services, thread policy. Output is shapes and comparisons, not
   numbers that vary from Mac to Mac. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/clock.h>
#include <mach/thread_policy.h>
static semaphore_t sem;
static mach_port_t rport;

static void *sig_thread(void *a) {
    usleep(50000);
    semaphore_signal(sem);
    return 0;
}

typedef struct {
    mach_msg_header_t h;
    mach_msg_body_t b;
    mach_msg_ool_descriptor_t ool;
    mach_msg_port_descriptor_t port;
    int n;
} msg_t;

typedef struct {
    msg_t m;
    mach_msg_trailer_t t;
} rmsg_t;

static void *send_thread(void *a) {
    msg_t m;
    vm_address_t data;
    mach_port_t extra;
    vm_allocate(mach_task_self(), &data, 8192, VM_FLAGS_ANYWHERE);
    strcpy((char *)data, "out of line payload");
    ((char *)data)[5000] = 'Z';
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &extra);
    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
    m.h.msgh_size = sizeof m;
    m.h.msgh_remote_port = rport;
    m.h.msgh_id = 4242;
    m.b.msgh_descriptor_count = 2;
    m.ool.address = (void *)data;
    m.ool.size = 8192;
    m.ool.deallocate = TRUE;
    m.ool.copy = MACH_MSG_VIRTUAL_COPY;
    m.ool.type = MACH_MSG_OOL_DESCRIPTOR;
    m.port.name = extra;
    m.port.disposition = MACH_MSG_TYPE_MAKE_SEND;
    m.port.type = MACH_MSG_PORT_DESCRIPTOR;
    m.n = 77;
    printf(
        "send %d\n", mach_msg(&m.h, MACH_SEND_MSG, sizeof m, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL));
    return 0;
}

int main(void) {
    kern_return_t kr;
    pthread_t t;
    setvbuf(stdout, 0, _IONBF, 0);
    /* semaphores */
    kr = semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0);
    printf("semaphore_create %d", kr);
    {
        mach_timespec_t ts = {0, 20000000};
        printf(" timedwait timeout %d", semaphore_timedwait(sem, ts) == KERN_OPERATION_TIMED_OUT);
    }
    pthread_create(&t, 0, sig_thread, 0);
    printf(" wait signalled %d", semaphore_wait(sem));
    pthread_join(t, 0);
    semaphore_signal(sem);
    semaphore_signal(sem);
    printf(" two signals %d %d", semaphore_wait(sem), semaphore_wait(sem));
    printf(" signal_all %d destroy %d\n", semaphore_signal_all(sem), semaphore_destroy(mach_task_self(), sem));
    /* a complex message between threads */
    {
        rmsg_t r;
        mach_port_type_t pt = 0;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rport);
        mach_port_insert_right(mach_task_self(), rport, rport, MACH_MSG_TYPE_MAKE_SEND);
        pthread_create(&t, 0, send_thread, 0);
        memset(&r, 0, sizeof r);
        kr = mach_msg(&r.m.h, MACH_RCV_MSG, 0, sizeof r, rport, 2000, MACH_PORT_NULL);
        pthread_join(t, 0);
        printf("receive %d id %d complex %d descriptors %u n %d", kr, r.m.h.msgh_id,
            !!(r.m.h.msgh_bits & MACH_MSGH_BITS_COMPLEX), r.m.b.msgh_descriptor_count, r.m.n);
        printf(" ool size %u '%s' far byte %c", r.m.ool.size, (char *)r.m.ool.address, ((char *)r.m.ool.address)[5000]);
        mach_port_type(mach_task_self(), r.m.port.name, &pt);
        printf(" port right send %d\n", !!(pt & MACH_PORT_TYPE_SEND));
        vm_deallocate(mach_task_self(), (vm_address_t)r.m.ool.address, r.m.ool.size);
    }
    /* task and threads */
    {
        struct task_basic_info bi;
        mach_msg_type_number_t n = TASK_BASIC_INFO_COUNT;
        thread_act_array_t th;
        mach_msg_type_number_t nt;
        thread_basic_info_data_t tb;
        mach_msg_type_number_t tn = THREAD_BASIC_INFO_COUNT;
        kr = task_info(mach_task_self(), TASK_BASIC_INFO, (task_info_t)&bi, &n);
        printf("task_info %d resident>1M %d virtual>resident %d", kr, bi.resident_size > 1000000,
            bi.virtual_size > bi.resident_size);
        kr = task_threads(mach_task_self(), &th, &nt);
        printf(" task_threads %d count>=1 %d", kr, nt >= 1);
        kr = thread_info(mach_thread_self(), THREAD_BASIC_INFO, (thread_info_t)&tb, &tn);
        printf(" thread_info %d running %d", kr, tb.run_state == TH_STATE_RUNNING);
        {
            struct task_thread_times_info tt;
            mach_msg_type_number_t ttn = TASK_THREAD_TIMES_INFO_COUNT;
            printf(" thread_times %d\n", task_info(mach_task_self(), TASK_THREAD_TIMES_INFO, (task_info_t)&tt, &ttn));
        }
        vm_deallocate(mach_task_self(), (vm_address_t)th, nt * sizeof(thread_act_t));
    }
    {
        vm_statistics_data_t vs;
        mach_msg_type_number_t n = HOST_VM_INFO_COUNT;
        host_basic_info_data_t hb;
        mach_msg_type_number_t hn = HOST_BASIC_INFO_COUNT;
        host_load_info_data_t hl;
        mach_msg_type_number_t ln = HOST_LOAD_INFO_COUNT;
        kr = host_statistics(mach_host_self(), HOST_VM_INFO, (host_info_t)&vs, &n);
        printf("host vm %d free>0 %d", kr, vs.free_count > 0);
        kr = host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&hb, &hn);
        printf(" basic %d cpus>=1 %d memory>0 %d", kr, hb.avail_cpus >= 1, hb.max_mem > 0);
        kr = host_statistics(mach_host_self(), HOST_LOAD_INFO, (host_info_t)&hl, &ln);
        printf(" load %d", kr);
        {
            processor_cpu_load_info_t li;
            natural_t nc;
            mach_msg_type_number_t ic;
            kr =
                host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &nc, (processor_info_array_t *)&li, &ic);
            printf(" cpu load %d cpus match %d\n", kr, nc == hb.avail_cpus);
            if (!kr) vm_deallocate(mach_task_self(), (vm_address_t)li, ic * sizeof(int));
        }
    }
    /* virtual memory */
    {
        vm_address_t a = 0, b = 0;
        vm_size_t sz;
        vm_region_basic_info_data_t ri;
        mach_msg_type_number_t rn = VM_REGION_BASIC_INFO_COUNT;
        mach_port_t on;
        vm_offset_t rd;
        mach_msg_type_number_t rdn;
        kr = vm_allocate(mach_task_self(), &a, 3 * 4096, VM_FLAGS_ANYWHERE);
        printf("vm_allocate %d zeroed %d", kr, ((int *)a)[100] == 0);
        strcpy((char *)a, "region data");
        kr = vm_protect(mach_task_self(), a + 4096, 4096, FALSE, VM_PROT_READ);
        printf(" protect %d", kr);
        {
            vm_address_t q = a;
            kr = vm_region(mach_task_self(), &q, &sz, VM_REGION_BASIC_INFO, (vm_region_info_t)&ri, &rn, &on);
            printf(" region %d at %d size %lu prot %d", kr, q == a, (unsigned long)sz, ri.protection);
        }
        {
            vm_address_t q = a + 4096;
            rn = VM_REGION_BASIC_INFO_COUNT;
            vm_region(mach_task_self(), &q, &sz, VM_REGION_BASIC_INFO, (vm_region_info_t)&ri, &rn, &on);
            printf(" second page prot %d", ri.protection);
        }
        kr = vm_read(mach_task_self(), a, 4096, &rd, &rdn);
        printf(" vm_read %d '%s'", kr, (char *)rd);
        vm_deallocate(mach_task_self(), rd, rdn);
        kr = vm_allocate(mach_task_self(), &b, 4096, VM_FLAGS_ANYWHERE);
        kr = vm_copy(mach_task_self(), a, 4096, b);
        printf(" vm_copy %d '%s'", kr, (char *)b);
        {
            vm_address_t fixed = a;
            printf(
                " fixed over used %d\n", vm_allocate(mach_task_self(), &fixed, 4096, VM_FLAGS_FIXED) == KERN_NO_SPACE);
        }
        vm_deallocate(mach_task_self(), a, 3 * 4096);
        vm_deallocate(mach_task_self(), b, 4096);
    }
    /* time */
    {
        mach_timebase_info_data_t tb;
        uint64_t t0, t1;
        clock_serv_t cs;
        mach_timespec_t m1, m2;
        mach_timebase_info(&tb);
        t0 = mach_absolute_time();
        usleep(100000);
        t1 = mach_absolute_time();
        {
            double ms = (double)(t1 - t0) * tb.numer / tb.denom / 1e6;
            printf(
                "timebase ok %d 100ms measured %s", tb.numer > 0 && tb.denom > 0, ms > 95 && ms < 200 ? "ok" : "off");
        }
        host_get_clock_service(mach_host_self(), CALENDAR_CLOCK, &cs);
        clock_get_time(cs, &m1);
        printf(" calendar year>=2009 %d", m1.tv_sec > 1230000000);
        host_get_clock_service(mach_host_self(), SYSTEM_CLOCK, &cs);
        clock_get_time(cs, &m1);
        usleep(50000);
        clock_get_time(cs, &m2);
        printf(" system clock advances %d\n",
            m2.tv_sec * 1000000000LL + m2.tv_nsec > m1.tv_sec * 1000000000LL + m1.tv_nsec);
    }
    /* thread policy */
    {
        thread_extended_policy_data_t ep = {FALSE};
        thread_precedence_policy_data_t pp = {10};
        thread_time_constraint_policy_data_t tc = {50000, 10000, 20000, TRUE};
        printf("extended policy %d", thread_policy_set(mach_thread_self(), THREAD_EXTENDED_POLICY, (thread_policy_t)&ep,
                                         THREAD_EXTENDED_POLICY_COUNT));
        printf(" precedence %d", thread_policy_set(mach_thread_self(), THREAD_PRECEDENCE_POLICY, (thread_policy_t)&pp,
                                     THREAD_PRECEDENCE_POLICY_COUNT));
        printf(" time constraint %d", thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY,
                                          (thread_policy_t)&tc, THREAD_TIME_CONSTRAINT_POLICY_COUNT));
        {
            thread_extended_policy_data_t g;
            mach_msg_type_number_t n = THREAD_EXTENDED_POLICY_COUNT;
            boolean_t def = 0;
            printf(" get %d\n",
                thread_policy_get(mach_thread_self(), THREAD_EXTENDED_POLICY, (thread_policy_t)&g, &n, &def));
        }
    }
    return 0;
}
