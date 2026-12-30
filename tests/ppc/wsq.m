/* wsq: NSWorkspace lookups of this Mac's applications - fullPathForApplication:, absolutePathForAppBundleWith-
   Identifier:, launchedApplications contains the Finder, launchAppWithBundleIdentifier: of the running Finder
   without activation, getInfoForFile: of /Applications, URLForApplicationToOpen-free (10.5 API only), file type
   of a folder, isFilePackageAtPath: of an app. gcc -arch ppc -o wsq wsq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    NSWorkspace *ws = [NSWorkspace sharedWorkspace];
    NSString *app = nil, *type = nil;
    BOOL ok;
    NSArray *la;
    NSUInteger i;
    int finder = 0;
    printf("fullPath TextEdit %s\n", [ws fullPathForApplication:@"TextEdit"] ? "found" : "nil");
    printf("bundle id Finder %s\n", [ws absolutePathForAppBundleWithIdentifier:@"com.apple.finder"] ? "found" : "nil");
    la = [ws launchedApplications];
    for (i = 0; i < [la count]; i++)
        if ([[[la objectAtIndex:i] objectForKey:@"NSApplicationBundleIdentifier"] isEqual:@"com.apple.finder"])
            finder = 1;
    printf("launchedApplications has Finder %d\n", finder);
    printf("launch running Finder %d\n",
        [ws launchAppWithBundleIdentifier:@"com.apple.finder"
                                   options:NSWorkspaceLaunchWithoutActivation | NSWorkspaceLaunchAsync
            additionalEventParamDescriptor:nil
                          launchIdentifier:NULL]);
    ok = [ws getInfoForFile:@"/Applications" application:&app type:&type];
    printf("getInfoForFile /Applications %d type %s\n", ok, [type length] ? "set" : "empty");
    printf("package TextEdit %d\n", [ws isFilePackageAtPath:[ws fullPathForApplication:@"TextEdit"]]);
    [p release];
    return 0;
}
