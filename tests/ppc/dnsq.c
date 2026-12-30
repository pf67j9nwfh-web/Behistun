/* dnsq: name lookups - getaddrinfo with and without hints and services, numeric hosts, gethostbyname,
   getnameinfo of 127.0.0.1; error codes and counts only. gcc -arch ppc -o dnsq dnsq.c */
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>

static void gai(const char *host, const char *serv, int fam, int type, int flags) {
    struct addrinfo h, *r = 0, *p;
    int n = 0, e;
    memset(&h, 0, sizeof h);
    h.ai_family = fam;
    h.ai_socktype = type;
    h.ai_flags = flags;
    e = getaddrinfo(host, serv, &h, &r);
    for (p = r; p; p = p->ai_next) n++;
    printf("getaddrinfo(%s, %s, fam %d, type %d, flags %#x) -> %d, %d entries\n", host ? host : "NULL",
        serv ? serv : "NULL", fam, type, flags, e, n);
    if (r) freeaddrinfo(r);
}

int main(void) {
    struct hostent *he;
    char host[256], serv[32];
    struct sockaddr_in a;
    gai("localhost", "80", 0, SOCK_STREAM, 0);
    gai("localhost", "80", AF_INET, SOCK_STREAM, 0);
    gai("localhost", NULL, AF_INET, 0, 0);
    gai("localhost", NULL, 0, 0, 0);
    gai("127.0.0.1", "80", 0, SOCK_STREAM, 0);
    gai("127.0.0.1", NULL, AF_INET, 0, AI_NUMERICHOST);
    gai("::1", NULL, AF_INET6, 0, AI_NUMERICHOST);
    gai(NULL, "80", AF_INET, SOCK_STREAM, AI_PASSIVE);
    gai("localhost", "http", AF_INET, SOCK_STREAM, 0);
    he = gethostbyname("localhost");
    printf("gethostbyname(localhost) -> %s\n",
        he && he->h_addr_list[0] ? inet_ntoa(*(struct in_addr *)he->h_addr_list[0]) : "NULL");
    he = gethostbyname("127.0.0.1");
    printf("gethostbyname(127.0.0.1) -> %s\n", he && he->h_addr_list[0] ? "ok" : "NULL");
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(80);
    printf("getnameinfo numeric -> %d", getnameinfo((struct sockaddr *)&a, sizeof a, host, sizeof host, serv,
                                            sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV));
    printf(" %s %s\n", host, serv);
    printf("getnameinfo name -> %d",
        getnameinfo((struct sockaddr *)&a, sizeof a, host, sizeof host, serv, sizeof serv, 0));
    printf(" %s %s\n", host, serv);
    {
        struct servent *se = getservbyname("http", "tcp");
        printf("getservbyname(http) -> %d\n", se ? ntohs(se->s_port) : -1);
    }
    {
        struct protoent *pe = getprotobyname("tcp");
        printf("getprotobyname(tcp) -> %d\n", pe ? pe->p_proto : -1);
    }
    return 0;
}
