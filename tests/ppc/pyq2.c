/* pyq2: Snow Leopard's Python 2.6 embedded (Py_Main) running pyq2.py from this program's folder - a wide pass
   through the standard library (see pyq2.py). gcc -arch ppc -o pyq pyq.c -framework Python */
#include <Python/Python.h>
#include <libgen.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    char self[1024], script[1100], *av[2];
    snprintf(self, sizeof self, "%s", argv[0]);
    snprintf(script, sizeof script, "%s/pyq2.py", dirname(self));
    av[0] = argv[0];
    av[1] = script;
    return Py_Main(2, av);
}
