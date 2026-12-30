/* xpq: NSXMLDocument XPath and XQuery, NSXMLParser events */
#import <Foundation/Foundation.h>
@interface PD : NSObject {
  @public
    int starts, chars;
}
@end
@implementation PD

- (void)parser:(NSXMLParser *)p
    didStartElement:(NSString *)e
       namespaceURI:(NSString *)n
      qualifiedName:(NSString *)q
         attributes:(NSDictionary *)a {
    starts++;
}

- (void)parser:(NSXMLParser *)p foundCharacters:(NSString *)s {
    chars += (int)[s length];
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSError *err = nil;
    NSData *x = [@"<r a='1'><i n='1'>one</i><i n='2'>two &amp; three</i><g><i n='3'>four</i></g></r>"
        dataUsingEncoding:NSUTF8StringEncoding];
    NSXMLDocument *doc = [[NSXMLDocument alloc] initWithData:x options:0 error:&err];
    const char *q[] = {"//i", "/r/i", "/r/i[2]", "//i[@n='3']", "count(//i)", "r/g/i", "*", "//i/text()", "//@n"};
    int k;
    for (k = 0; k < 9; k++) {
        NSArray *n = [doc nodesForXPath:[NSString stringWithUTF8String:q[k]] error:&err];
        printf("nodesForXPath %-14s %lu%s", q[k], (unsigned long)[n count], err ? " err" : "");
        if ([n count]) printf(" first '%s'", [[[n objectAtIndex:0] stringValue] UTF8String]);
        printf("\n");
        err = nil;
    }
    {
        NSArray *n = [[doc rootElement] nodesForXPath:@"i" error:&err];
        printf("element-relative 'i' %lu\n", (unsigned long)[n count]);
    }
    {
        NSArray *r = [doc objectsForXQuery:@"for $i in //i return string($i/@n)" error:&err];
        printf("xquery %lu %s\n", (unsigned long)[r count], err ? [[err localizedDescription] UTF8String] : "");
    }
    {
        NSXMLParser *p = [[NSXMLParser alloc] initWithData:x];
        PD *d = [PD new];
        [p setDelegate:d];
        printf("NSXMLParser parse %d starts %d chars %d\n", [p parse], d->starts, d->chars);
    }
    [pool release];
    return 0;
}
