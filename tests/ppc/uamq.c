/* uamq: the URL Access Manager (Carbon, deprecated since 10.4; old updaters and downloaders use it): a file:// URL
   into a handle and into a file, an HTTP GET from a server on this machine (127.0.0.1, started by the probe as a
   child: a tiny one-shot responder), URLGetProperty of the status code and MIME type, and a missing file.
   gcc -arch ppc -O1 -o uamq uamq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static const char body[] = "hello from uamq\nline two\n";

static int serve_once(int *port) { /* fork a child that answers one GET, return its pid */
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1, pid;
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) return -1;
    getsockname(s, (struct sockaddr *)&a, &l);
    *port = ntohs(a.sin_port);
    pid = fork();
    if (pid == 0) {
        int c = accept(s, NULL, NULL);
        char req[2048], hdr[256];
        ssize_t n = read(c, req, sizeof req - 1);
        (void)n;
        snprintf(hdr, sizeof hdr, "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\n\r\n",
            (int)strlen(body));
        write(c, hdr, strlen(hdr));
        write(c, body, strlen(body));
        close(c);
        _exit(0);
    }
    close(s);
    return pid;
}

int main(void) {
    char path[] = "/tmp/uamq-src.txt", url[300];
    FILE *f = fopen(path, "w");
    OSStatus e;
    Handle h;
    setvbuf(stdout, NULL, _IONBF, 0);
    fputs(body, f);
    fclose(f);
    snprintf(url, sizeof url, "file://%s", path);
    h = NewHandle(0);
    e = URLSimpleDownload(url, NULL, h, 0, NULL, NULL);
    printf("file URL into a handle: %d, %ld bytes, same %d\n", (int)e, (long)GetHandleSize(h),
        GetHandleSize(h) == (Size)strlen(body) && !memcmp(*h, body, strlen(body)));
    DisposeHandle(h);
    {
        FSRef dir;
        FSSpec spec;
        HFSUniStr255 nm;
        UniChar u[] = {'u', 'a', 'm', 'q', '-', 'o', 'u', 't', '.', 't', 'x', 't'};
        FSPathMakeRef((const UInt8 *)"/tmp", &dir, NULL);
        unlink("/tmp/uamq-out.txt");
        FSCreateFileUnicode(&dir, 12, u, kFSCatInfoNone, NULL, NULL, &spec);
        (void)nm;
        e = URLSimpleDownload(url, &spec, NULL, kURLReplaceExistingFlag, NULL, NULL);
        {
            char b[200] = "";
            FILE *g = fopen("/tmp/uamq-out.txt", "r");
            size_t n = g ? fread(b, 1, sizeof b - 1, g) : 0;
            if (g) fclose(g);
            printf("file URL into a file: %d, %d bytes, same %d\n", (int)e, (int)n,
                n == strlen(body) && !memcmp(b, body, n));
        }
        unlink("/tmp/uamq-out.txt");
    }
    h = NewHandle(0);
    e = URLSimpleDownload("file:///tmp/uamq-no-such-file", NULL, h, 0, NULL, NULL);
    printf("missing file: %s\n", e ? "error" : "no error");
    DisposeHandle(h);
    {
        int port = 0, pid = serve_once(&port), st;
        URLReference r = NULL;
        char hu[100];
        snprintf(hu, sizeof hu, "http://127.0.0.1:%d/x.txt", port);
        h = NewHandle(0);
        e = URLNewReference(hu, &r);
        if (!e) e = URLDownload(r, NULL, h, 0, NULL, NULL);
        printf("HTTP GET: %d, %ld bytes, same %d\n", (int)e, (long)GetHandleSize(h),
            GetHandleSize(h) == (Size)strlen(body) && !memcmp(*h, body, strlen(body)));
        if (r) {
            SInt32 code = 0;
            char mime[64] = "";
            OSStatus e1 = URLGetProperty(r, kURLHTTPRespHeader, mime, 0);
            (void)e1;
            URLGetProperty(r, kURLStatusString, mime, sizeof mime);
            e1 = URLGetProperty(r, kURLResourceSize, &code, sizeof code);
            printf("resource size %d (%d)\n", (int)code, (int)e1);
            memset(mime, 0, sizeof mime);
            e1 = URLGetProperty(r, kURLMIMEType, mime, sizeof mime - 1);
            printf("MIME type %s (%d)\n", e1 ? "-" : mime, (int)e1);
            URLDisposeReference(r);
        }
        DisposeHandle(h);
        if (pid > 0) {
            kill(pid, SIGTERM);
            waitpid(pid, &st, 0);
        }
    }
    unlink(path);
    printf("done\n");
    return 0;
}
