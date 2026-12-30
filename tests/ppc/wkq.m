/* wkq: WebKit offscreen - a WebView loads an HTML string (CSS, script), the frame load delegate fires, JavaScript
   through stringByEvaluatingJavaScriptFromString and the WebScriptObject bridge, DOM API from Objective-C,
   a form, localStorage-free. Results are text only. gcc -arch ppc -o wkq wkq.m -framework Cocoa -framework WebKit */
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
@interface D : NSObject {
  @public
    int done;
}
@end
@implementation D

- (void)webView:(WebView *)w didFinishLoadForFrame:(WebFrame *)f {
    if (f == [w mainFrame]) done = 1;
}

- (void)webView:(WebView *)w didFailLoadWithError:(NSError *)e forFrame:(WebFrame *)f {
    done = 2;
}

- (void)webView:(WebView *)w runJavaScriptAlertPanelWithMessage:(NSString *)m initiatedByFrame:(WebFrame *)f {
    printf("alert %s\n", [m UTF8String]);
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    WebView *w = [[WebView alloc] initWithFrame:NSMakeRect(0, 0, 400, 300) frameName:nil groupName:nil];
    D *d = [D new];
    NSDate *end;
    NSString *html =
        @"<html><head><title>Probe Page</title><style>#b{width:123px;padding:5px;border:2px solid red}</style>"
         "<script>function fib(n){return n<2?n:fib(n-1)+fib(n-2)} var data={a:[1,2,3],s:'x\\u00e9'};</script></head>"
         "<body><div id='b'>box</div><ul><li>one</li><li>two</li><li>three</li></ul><form><input id='i' value='typed'></form></body></html>";
    [w setFrameLoadDelegate:d];
    [w setUIDelegate:d];
    [[w mainFrame] loadHTMLString:html baseURL:[NSURL URLWithString:@"http://example.invalid/"]];
    end = [NSDate dateWithTimeIntervalSinceNow:15];
    while (!d->done && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    printf("load %d title %s\n", d->done, [[w mainFrameTitle] UTF8String]);
    printf("js fib(20) %s\n", [[w stringByEvaluatingJavaScriptFromString:@"fib(20)"] UTF8String]);
    printf("js json %s\n",
        [[w stringByEvaluatingJavaScriptFromString:@"JSON ? JSON.stringify(data) : 'nojson'"] UTF8String]);
    printf("js li count %s offsetWidth %s\n",
        [[w stringByEvaluatingJavaScriptFromString:@"document.getElementsByTagName('li').length"] UTF8String],
        [[w stringByEvaluatingJavaScriptFromString:@"document.getElementById('b').offsetWidth"] UTF8String]);
    printf("js regex %s date %s\n",
        [[w stringByEvaluatingJavaScriptFromString:@"'a1b22c333'.replace(/\\d+/g, function(m){return m.length})"]
            UTF8String],
        [[w stringByEvaluatingJavaScriptFromString:
                @"new Date(Date.UTC(2009,7,28,12,0,0)).toISOString ? new Date(Date.UTC(2009,7,28,12,0,0)).toISOString() : 'noiso'"]
            UTF8String]);
    {
        WebScriptObject *win = [w windowScriptObject];
        id r = [win callWebScriptMethod:@"fib" withArguments:[NSArray arrayWithObject:[NSNumber numberWithInt:10]]];
        printf("bridge fib(10) %s\n", [[r description] UTF8String]);
    }
    {
        DOMDocument *doc = [[w mainFrame] DOMDocument];
        DOMElement *li = [doc createElement:@"li"];
        [li setTextContent:@"four"];
        [[[doc getElementsByTagName:@"ul"] item:0] appendChild:li];
        printf("dom li now %s input %s\n",
            [[w stringByEvaluatingJavaScriptFromString:@"document.getElementsByTagName('li').length"] UTF8String],
            [[(DOMHTMLInputElement *)[doc getElementById:@"i"] value] UTF8String]);
    }
    [w stringByEvaluatingJavaScriptFromString:@"alert('hi from js')"];
    printf("text %s\n", [[[[[w mainFrame] DOMDocument] body] innerText] UTF8String] ? "has text" : "none");
    [pool release];
    return 0;
}
