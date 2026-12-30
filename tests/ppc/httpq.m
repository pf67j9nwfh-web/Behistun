/* httpq: HTTP client stacks over loopback only - an in-process thread answers on 127.0.0.1 (no files served);
   CFReadStreamCreateForHTTPRequest, NSURLConnection synchronous GET and POST, NSURL file: and data: loading,
   response headers and status. gcc -arch ppc -o httpq httpq.m -framework Foundation -framework CoreServices */
#import <Foundation/Foundation.h>
#include <CoreServices/CoreServices.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <unistd.h>
static int ls, port;

static void *srv(void *x) {
    for (;;) {
        int c = accept(ls, 0, 0);
        char b[4096];
        int n = 0, k;
        const char *body;
        char resp[512];
        if (c < 0) return 0;
        while (n < (int)sizeof b - 1 && (k = (int)read(c, b + n, sizeof b - 1 - n)) > 0) {
            n += k;
            b[n] = 0;
            if (strstr(b, "\r\n\r\n")) {
                char *cl = strcasestr(b, "Content-Length:");
                if (!cl || (int)(n - (strstr(b, "\r\n\r\n") + 4 - b)) >= atoi(cl + 15)) break;
            }
        }
        body =
            !strncmp(b, "POST", 4) ? (strstr(b, "\r\n\r\n") ? strstr(b, "\r\n\r\n") + 4 : "") : "hello from loopback";
        snprintf(resp, sizeof resp,
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Probe: yes\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            (int)strlen(body), body);
        write(c, resp, strlen(resp));
        close(c);
    }
}

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    pthread_t t;
    NSString *url;
    ls = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, (struct sockaddr *)&a, sizeof a);
    listen(ls, 8);
    getsockname(ls, (struct sockaddr *)&a, &al);
    port = ntohs(a.sin_port);
    pthread_create(&t, 0, srv, 0);
    url = [NSString stringWithFormat:@"http://127.0.0.1:%d/x", port];
    {
        CFHTTPMessageRef m =
            CFHTTPMessageCreateRequest(0, CFSTR("GET"), (CFURLRef)[NSURL URLWithString:url], kCFHTTPVersion1_1);
        CFReadStreamRef rs = CFReadStreamCreateForHTTPRequest(0, m);
        UInt8 buf[256];
        CFIndex n, tot = 0;
        char body[256] = "";
        CFReadStreamOpen(rs);
        while ((n = CFReadStreamRead(rs, buf, sizeof buf)) > 0) {
            memcpy(body + tot, buf, (size_t)n);
            tot += n;
        }
        body[tot] = 0;
        CFHTTPMessageRef resp = (CFHTTPMessageRef)CFReadStreamCopyProperty(rs, kCFStreamPropertyHTTPResponseHeader);
        printf("CFHTTP status %ld header %s body %s\n", resp ? (long)CFHTTPMessageGetResponseStatusCode(resp) : -1L,
            resp ? [(NSString *)CFHTTPMessageCopyHeaderFieldValue(resp, CFSTR("X-Probe")) UTF8String] : "-", body);
    }
    {
        NSHTTPURLResponse *r = nil;
        NSError *e = nil;
        NSData *d = [NSURLConnection sendSynchronousRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:url]]
                                          returningResponse:(NSURLResponse **)&r
                                                      error:&e];
        printf("NSURLConnection GET %ld %s type %s\n", (long)[r statusCode],
            d ? [[[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease] UTF8String] : "nil",
            [[r MIMEType] UTF8String]);
    }
    {
        NSMutableURLRequest *q = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:url]];
        NSHTTPURLResponse *r = nil;
        NSData *d;
        [q setHTTPMethod:@"POST"];
        [q setHTTPBody:[@"posted body 123" dataUsingEncoding:NSUTF8StringEncoding]];
        d = [NSURLConnection sendSynchronousRequest:q returningResponse:(NSURLResponse **)&r error:0];
        printf("NSURLConnection POST %ld echo %s\n", (long)[r statusCode],
            d ? [[[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease] UTF8String] : "nil");
    }
    {
        NSData *d = [NSData dataWithContentsOfURL:[NSURL URLWithString:@"data:text/plain;base64,aGVsbG8gZGF0YQ=="]];
        NSString *s = [NSString stringWithContentsOfURL:[NSURL fileURLWithPath:@"/etc/hosts"]
                                               encoding:NSUTF8StringEncoding
                                                  error:0];
        printf("data: url %s file: url %s\n",
            d ? [[[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease] UTF8String] : "nil",
            [s length] ? "read" : "nil");
    }
    [p release];
    return 0;
}
