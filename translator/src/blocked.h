/* blocked.h - OAH_BLOCKED_NAMES (App Settings > Network > Block server names): servers a program doesn't find. Looking
   one up fails at once, as if there were no such server. Names between commas, semicolons or white space, so that lines
   of a hosts file work too: an address among them is not a name. "localhost" is never blocked. */
#ifndef BLOCKED_H
#define BLOCKED_H
#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int name_blocked(const char *name) {
    static const char SEP[] = ", ;\t\r\n";
    const char *p = getenv("OAH_BLOCKED_NAMES");
    char addr[16];
    size_t n, k;
    if (!p || !*p || !name || !(n = strlen(name))) return 0;
    if (name[n - 1] == '.') n--; /* (a full name's last dot) */
    if ((n == 9 && !strncasecmp(name, "localhost", 9)) || inet_pton(AF_INET, name, addr) == 1 ||
        inet_pton(AF_INET6, name, addr) == 1)
        return 0;
    for (; *(p += strspn(p, SEP)); p += k) {
        k = strcspn(p, SEP);
        if (n && (k == n || (k == n + 1 && p[n] == '.')) && !strncasecmp(p, name, n)) return 1;
    }
    return 0;
}
#endif
