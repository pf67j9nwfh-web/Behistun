/* The smallest coreservicesd client: one Gestalt call. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

int main(void) {
    SInt32 v = 0;
    OSErr e = Gestalt(gestaltSystemVersion, &v);
    printf("gestalt %d %d\n", e, v > 0x1000);
    return 0;
}
