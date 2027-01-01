/* libSystem must be listed under its own name although /usr/lib/libgcc_s.1.dylib, a link to it on 10.6, is loaded first.
   Adobe's licensing library looks it up by that name (Photoshop CS4 hung after its license page).
   Build: gcc -arch ppc -mmacosx-version-min=10.4 -isysroot /Developer/SDKs/MacOSX10.5.sdk -nodefaultlibs -o imgname
   imgname.c /usr/lib/libgcc_s.1.dylib -lSystem -lgcc; prints PASS or FAIL. */
#include <stdio.h>
#include <string.h>
#include <mach-o/dyld.h>

int main(void) {
    unsigned i, sys = 0;
    for (i = 1; i < _dyld_image_count(); i++) sys += !strncmp(_dyld_get_image_name(i), "/usr/lib/libSystem.", 19);
    puts(sys == 1 ? "PASS" : "FAIL");
    return sys != 1;
}
