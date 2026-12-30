// netq3: networking classes against a server in this process (a BSD socket thread speaking minimal HTTP):
// NSStream pair from +getStreamsToHost (write a request, read the reply through stream events), NSURLConnection
// with cookies stored in NSHTTPCookieStorage and sent back, NSURLCache store and lookup, NSURLDownload of a
// file: URL to a destination, CFHost resolution of localhost. Facts only.
#import <Foundation/Foundation.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <unistd.h>

static int gPort;
static volatile int gReady;
static char gLastCookie[128];

static void *server(void *a) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1, i;
    struct sockaddr_in sa;
    socklen_t l = sizeof sa;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, (struct sockaddr *)&sa, sizeof sa);
    listen(s, 4);
    getsockname(s, (struct sockaddr *)&sa, &l);
    gPort = ntohs(sa.sin_port);
    gReady = 1;
    for (i = 0; i < 3; i++) {
        int c = accept(s, 0, 0);
        char b[4096];
        ssize_t n = 0, t = 0;
        while (t < (ssize_t)sizeof b - 1 && (n = read(c, b + t, sizeof b - 1 - t)) > 0) {
            t += n;
            b[t] = 0;
            if (strstr(b, "\r\n\r\n")) break;
        }
        b[t > 0 ? t : 0] = 0;
        char *ck = strstr(b, "Cookie: ");
        if (ck) { sscanf(ck + 8, "%127[^\r]", gLastCookie); }
        const char *body = strstr(b, "GET /two") ? "second" : "first body";
        char r[512];
        snprintf(r, sizeof r,
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nSet-Cookie: sid=abc123; Path=/\r\nCache-Control: max-age=600\r\nConnection: close\r\n\r\n%s",
            (int)strlen(body), body);
        write(c, r, strlen(r));
        close(c);
    }
    close(s);
    return 0;
}

@interface SD : NSObject {
  @public
    NSMutableData *got;
    BOOL done, opened;
}
@end
@implementation SD

- (void)stream:(NSStream *)s handleEvent:(NSStreamEvent)e {
    if (e == NSStreamEventOpenCompleted) opened = YES;
    if (e == NSStreamEventHasSpaceAvailable && [s isKindOfClass:[NSOutputStream class]]) {
        const char *req = "GET /stream HTTP/1.0\r\n\r\n";
        [(NSOutputStream *)s write:(const uint8_t *)req maxLength:strlen(req)];
        [s close];
        [s removeFromRunLoop:[NSRunLoop currentRunLoop] forMode:NSDefaultRunLoopMode];
    }
    if (e == NSStreamEventHasBytesAvailable) {
        uint8_t b[512];
        NSInteger n = [(NSInputStream *)s read:b maxLength:sizeof b];
        if (n > 0) [got appendBytes:b length:n];
    }
    if (e == NSStreamEventEndEncountered) done = YES;
}

@end
@interface DL : NSObject {
  @public
    BOOL done;
    NSString *dest;
}
@end
@implementation DL

- (void)download:(NSURLDownload *)d decideDestinationWithSuggestedFilename:(NSString *)f {
    [d setDestination:dest allowOverwrite:YES];
}

- (void)downloadDidFinish:(NSURLDownload *)d {
    done = YES;
}

- (void)download:(NSURLDownload *)d didFailWithError:(NSError *)e {
    printf("download failed %ld\n", (long)[e code]);
    done = YES;
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    pthread_t t;
    pthread_create(&t, 0, server, 0);
    while (!gReady) usleep(1000);
    NSInputStream *in = nil;
    NSOutputStream *out = nil;
    [NSStream getStreamsToHost:[NSHost hostWithAddress:@"127.0.0.1"] port:gPort inputStream:&in outputStream:&out];
    SD *sd = [SD new];
    sd->got = [NSMutableData new];
    [in setDelegate:sd];
    [out setDelegate:sd];
    [in scheduleInRunLoop:[NSRunLoop currentRunLoop] forMode:NSDefaultRunLoopMode];
    [out scheduleInRunLoop:[NSRunLoop currentRunLoop] forMode:NSDefaultRunLoopMode];
    [in open];
    [out open];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:10];
    while (!sd->done && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    NSString *reply = [[[NSString alloc] initWithData:sd->got encoding:NSUTF8StringEncoding] autorelease];
    printf("stream opened %d done %d status line %d body %d\n", sd->opened, sd->done, [reply hasPrefix:@"HTTP/1.1 200"],
        [reply hasSuffix:@"first body"]);
    [in close];

    NSHTTPCookieStorage *jar = [NSHTTPCookieStorage sharedHTTPCookieStorage];
    [jar setCookieAcceptPolicy:NSHTTPCookieAcceptPolicyAlways];
    NSURL *u1 = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%d/one", gPort]];
    NSURLResponse *resp = nil;
    NSError *err = nil;
    NSMutableURLRequest *rq = [NSMutableURLRequest requestWithURL:u1
                                                      cachePolicy:NSURLRequestUseProtocolCachePolicy
                                                  timeoutInterval:10];
    NSData *d1 = [NSURLConnection sendSynchronousRequest:rq returningResponse:&resp error:&err];
    printf(
        "request one %lu bytes status %ld\n", (unsigned long)[d1 length], (long)[(NSHTTPURLResponse *)resp statusCode]);
    NSArray *cks = [jar cookiesForURL:u1];
    printf("cookies stored %lu name %s value %s\n", (unsigned long)[cks count], [[[cks lastObject] name] UTF8String],
        [[[cks lastObject] value] UTF8String]);
    NSURL *u2 = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%d/two", gPort]];
    NSData *d2 = [NSURLConnection sendSynchronousRequest:[NSURLRequest requestWithURL:u2]
                                       returningResponse:&resp
                                                   error:&err];
    printf("request two '%s' cookie sent '%s'\n",
        [[[[NSString alloc] initWithData:d2 encoding:NSUTF8StringEncoding] autorelease] UTF8String], gLastCookie);
    for (NSHTTPCookie *c in [jar cookiesForURL:u1]) [jar deleteCookie:c];
    printf("cookies after delete %lu\n", (unsigned long)[[jar cookiesForURL:u1] count]);

    NSURLCache *cache = [[NSURLCache alloc] initWithMemoryCapacity:1 << 20 diskCapacity:0 diskPath:nil];
    NSURLRequest *creq = [NSURLRequest requestWithURL:[NSURL URLWithString:@"http://example.invalid/x"]];
    NSHTTPURLResponse *cr = [[NSHTTPURLResponse alloc] initWithURL:[creq URL]
                                                          MIMEType:@"text/plain"
                                             expectedContentLength:5
                                                  textEncodingName:nil];
    NSCachedURLResponse *cached =
        [[NSCachedURLResponse alloc] initWithResponse:cr
                                                 data:[@"hello" dataUsingEncoding:NSUTF8StringEncoding]
                                             userInfo:nil
                                        storagePolicy:NSURLCacheStorageAllowedInMemoryOnly];
    [cache storeCachedResponse:cached forRequest:creq];
    NSCachedURLResponse *back = [cache cachedResponseForRequest:creq];
    printf("URL cache hit %d data %lu usage some %d\n", back != nil, (unsigned long)[[back data] length],
        [cache currentMemoryUsage] > 0);
    [cache removeAllCachedResponses];
    printf("URL cache after remove %d\n", [cache cachedResponseForRequest:creq] != nil);

    NSString *src = [NSString stringWithFormat:@"/tmp/netq3-src-%d.txt", getpid()],
             *dst = [NSString stringWithFormat:@"/tmp/netq3-dst-%d.txt", getpid()];
    [@"download me" writeToFile:src atomically:NO encoding:NSUTF8StringEncoding error:nil];
    DL *dl = [DL new];
    dl->dest = dst;
    NSURLDownload *down =
        [[NSURLDownload alloc] initWithRequest:[NSURLRequest requestWithURL:[NSURL fileURLWithPath:src]] delegate:dl];
    end = [NSDate dateWithTimeIntervalSinceNow:10];
    while (!dl->done && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    printf("download done %d content '%s'\n", dl->done,
        [[NSString stringWithContentsOfFile:dst encoding:NSUTF8StringEncoding error:nil] UTF8String]);
    [down release];
    unlink([src fileSystemRepresentation]);
    unlink([dst fileSystemRepresentation]);

    CFHostRef h = CFHostCreateWithName(NULL, CFSTR("localhost"));
    CFStreamError se;
    Boolean ok = CFHostStartInfoResolution(h, kCFHostAddresses, &se);
    Boolean res = 0;
    CFArrayRef addrs = CFHostGetAddressing(h, &res);
    int has4 = 0;
    CFIndex k;
    for (k = 0; addrs && k < CFArrayGetCount(addrs); k++) {
        const struct sockaddr *s = (const struct sockaddr *)CFDataGetBytePtr(CFArrayGetValueAtIndex(addrs, k));
        if (s->sa_family == AF_INET && ((const struct sockaddr_in *)s)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
            has4 = 1;
    }
    printf("CFHost resolve %d resolved %d has 127.0.0.1 %d\n", ok, res, has4);
    CFRelease(h);
    pthread_join(t, 0);
    [pool release];
    return 0;
}
