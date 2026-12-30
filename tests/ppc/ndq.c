/* ndq: notify_register_dispatch - a block on a queue for each post of a name (10.6's CFTimeZone and printing
   watch com.apple.system.timezone and com.apple.printerPrefsChange so), and notify_cancel stopping it.
   gcc -arch ppc -O1 -o ndq ndq.c */
#include <notify.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    __block int got = 0, tokseen = -2;
    int tok = -1, tok2 = -1, i;
    uint32_t s;
    dispatch_queue_t q = dispatch_queue_create("ndq", NULL);
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    s = notify_register_dispatch("org.behistun.ndq.test", &tok, q, ^(int t) {
      got++;
      tokseen = t;
      dispatch_semaphore_signal(sem);
    });
    printf("register: %u token valid %s\n", s, tok >= 0 ? "yes" : "no");
    for (i = 0; i < 3; i++) {
        notify_post("org.behistun.ndq.test");
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2000000000LL))) {
            printf("post %d: no block\n", i);
            break;
        }
        usleep(50000);
    }
    printf("blocks run %d, with its token %s\n", got, tokseen == tok ? "yes" : "no");
    s = notify_register_dispatch("org.behistun.ndq.test", &tok2, dispatch_get_main_queue(), ^(int t) { (void)t; });
    printf("second registration %u, another token %s\n", s, tok2 != tok && tok2 >= 0 ? "yes" : "no");
    notify_cancel(tok2);
    printf("cancel: %u\n", notify_cancel(tok));
    notify_post("org.behistun.ndq.test");
    usleep(300000);
    printf("after cancel, blocks run %d\n", got);
    return 0;
}
