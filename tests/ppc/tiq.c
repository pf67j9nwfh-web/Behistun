/* tiq: terminfo through 10.6's ncurses (setupterm for several terminal types; numbers, flags and strings, tparm
   of cursor movement and colours). Facts only. */
#include <curses.h>
#include <term.h>
#include <stdio.h>
#include <string.h>

static void show(const char *t) {
    int err = 0, r = setupterm((char *)t, 1, &err);
    printf("%s: setupterm %d err %d", t, r, err);
    if (r == OK) {
        char *cup = tigetstr("cup"), *setaf = tigetstr("setaf"), *smso = tigetstr("smso");
        printf(" cols %d lines %d colors %d am %d", tigetnum("cols"), tigetnum("lines"), tigetnum("colors"),
            tigetflag("am"));
        printf(" cup %s", cup && cup != (char *)-1 ? "yes" : "no");
        if (cup && cup != (char *)-1) {
            char *s = tparm(cup, 5, 10);
            int i;
            printf(" ->");
            for (i = 0; s[i]; i++) printf(" %02x", (unsigned char)s[i]);
        }
        if (setaf && setaf != (char *)-1) {
            char *s = tparm(setaf, 3);
            printf(" setaf3 len %d", (int)strlen(s));
        }
        printf(" smso %d", smso && smso != (char *)-1 ? (int)strlen(smso) : -1);
        del_curterm(cur_term);
    }
    printf("\n");
}

int main(void) {
    show("vt100");
    show("xterm");
    show("xterm-256color");
    show("ansi");
    show("dumb");
    show("no-such-terminal");
    return 0;
}
