/* rbq: Snow Leopard's Ruby 1.8.7 embedded, running rbq.rb from this program's folder (see rbq.rb).
   gcc -arch ppc -o rbq rbq.c -framework Ruby */
#include <Ruby/ruby.h>
#include <libgen.h>
#include <stdio.h>

int main(int argc, char **argv) {
    char self[1024], script[1100], *av[2];
    snprintf(self, sizeof self, "%s", argv[0]);
    snprintf(script, sizeof script, "%s/rbq.rb", dirname(self));
    av[0] = "ruby";
    av[1] = script;
    ruby_init();
    ruby_options(2, av);
    ruby_run();
    return 0;
}
