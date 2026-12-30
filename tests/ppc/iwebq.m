/* iwebq: where NSWorkspace finds iWeb (com.apple.iWeb) and its CFBundleVersion - iWork's Send to iWeb asks this */
#import <Cocoa/Cocoa.h>

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    NSString *path = [[NSWorkspace sharedWorkspace] absolutePathForAppBundleWithIdentifier:@"com.apple.iWeb"];
    NSBundle *b = path ? [NSBundle bundleWithPath:path] : nil;
    printf("path: %s\n", path ? [path UTF8String] : "(none)");
    printf("version: %s\n", b ? [[[b infoDictionary] objectForKey:@"CFBundleVersion"] description].UTF8String : "-");
    printf("short: %s\n",
        b ? [[[b infoDictionary] objectForKey:@"CFBundleShortVersionString"] description].UTF8String : "-");
    [p release];
    return 0;
}
