/* bslq: bootstrap_look_up2 with BOOTSTRAP_PRIVILEGED_SERVER (8) for the distributed-notification server
   (CoreFoundation traps on 1100 there), and plain bootstrap_look_up: found or not, as CoreFoundation asks. Facts only.
 */
#include <servers/bootstrap.h>
#include <mach/mach.h>
#include <stdio.h>
extern kern_return_t bootstrap_look_up2(mach_port_t, const name_t, mach_port_t *, pid_t, uint64_t);

static void one(const char *n) {
    mach_port_t p = MACH_PORT_NULL, q = MACH_PORT_NULL, bp = MACH_PORT_NULL;
    kern_return_t r2, r;
    task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &bp);
    r2 = bootstrap_look_up2(bp, n, &p, 0, 8);
    r = bootstrap_look_up(bp, n, &q);
    printf("%s: look_up2 privileged %s, look_up %s\n", n,
        r2 == 0 && p ? "found"
        : r2 == 1100 ? "NOT PRIVILEGED"
                     : "not found",
        r == 0 && q ? "found" : "not found");
}

int main(void) {
    one("com.apple.distributed_notifications.2");
    /* (not the pasteboard: Behistun takes the privileged flag off for an app by design - Snow Leopard says NOT
     * PRIVILEGED) */
    return 0;
}
