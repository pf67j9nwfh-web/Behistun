/* tls9 PORT NAME ADDRESS [ITS PORT, 443]: translator/src/bbtls.c behind an ordinary port, for an old client (openssl
 * 0.9.8 s_client -ssl3, -tls1), as if Mac OS 9 had looked NAME up and connected to ADDRESS:443.  clang
 * tests/classic/tls9.c -framework Security -framework CoreFoundation -o /tmp/tls9 */
#include "../../translator/src/bbtls.c"
#include <arpa/inet.h>

int main(int n, char **v) {
    struct sockaddr_in s = {.sin_family = AF_INET, .sin_port = htons(atoi(v[1]))};
    int l = socket(AF_INET, SOCK_STREAM, 0), on = 1, i, c;
    u32 a = ntohl(inet_addr(v[3]));
    u8 d[600] = {0, 0, 0x80, 0, 0, 1, 0, 1};
    char *p, *q = strdup(v[2]);
    for (i = 12; (p = strsep(&q, ".")); i += d[i] + 1) {
        d[i] = strlen(p);
        memcpy(d + i + 1, p, d[i]);
    }
    memcpy(d + i, "\0\0\1\0\1\xc0\x0c\0\1\0\1\0\0\0\1\0\4", 17);
    i += 17;
    d[i++] = a >> 24;
    d[i++] = a >> 16;
    d[i++] = a >> 8;
    d[i++] = a;
    bb_tls_dns(d, i);
    {
        char h[128] = "";
        if (!name_of(a, h) || strcmp(h, v[2])) {
            puts("the name isn't found");
            return 1;
        }
    }
    logn = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(l, (struct sockaddr *)&s, sizeof s) || listen(l, 9)) {
        perror("port");
        return 1;
    }
    while ((c = accept(l, 0, 0)) >= 0) {
        struct job *j = malloc(sizeof *j);
        pthread_t t;
        fcntl(c, F_SETFL, O_NONBLOCK);
        j->fd = c;
        j->a = a;
        j->port = n > 4 ? atoi(v[4]) : 443;
        pthread_create(&t, 0, run, j);
        pthread_detach(t);
    }
    return 0;
}
