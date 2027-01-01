/* A program's own library next to it, with the name of one of the system's (Dreamweaver CS4's libCrypto.dylib): its own is
   loaded. Build: gcc -arch ppc -DLIB -dynamiclib -install_name @executable_path/libCrypto.dylib -o libCrypto.dylib ownlib.c;
   gcc -arch ppc -o ownlib ownlib.c libCrypto.dylib; prints PASS or FAIL (or dyld stops it: symbol not found). */
#ifdef LIB
int own_crypto(void) { return 42; }
#else
#include <stdio.h>
int own_crypto(void);
int main(void) {
    puts(own_crypto() == 42 ? "PASS" : "FAIL");
    return 0;
}
#endif
