/* fwq: frameworks no other test touches, each lightly and with a deterministic answer - ScriptingBridge (an
   SBApplication for the Finder: its class, isRunning answered), PubSub (a PSClient for this program, a feed made
   from a local RSS file and refreshed), InstantMessage (IMService list answered), IOBluetooth (the host controller
   looked up: answered), CoreLocation (locationServicesEnabled answered), Automator (an AMWorkflow made from a file
   that does not exist: an error), SyncServices (ISyncManager isEnabled answered), DiscRecording (the device list
   answered), Quartz Composer (a QCComposition from a missing file: nil; the attribute key constants),
   InputMethodKit (IMKServer class present), ImageCaptureCore (ICDeviceBrowser made and started, stopped).
   Each part prints a line, and the program ends by itself.
   gcc -arch ppc -O1 -o fwq fwq.m -framework Cocoa -framework ScriptingBridge -framework PubSub -framework
   InstantMessage -framework IOBluetooth -framework CoreLocation -framework Automator -framework SyncServices -framework
   DiscRecording -framework Quartz -framework InputMethodKit -framework ImageCaptureCore */
#import <Cocoa/Cocoa.h>
#import <ScriptingBridge/ScriptingBridge.h>
#import <PubSub/PubSub.h>
#import <InstantMessage/IMService.h>
#import <IOBluetooth/IOBluetooth.h>
#import <CoreLocation/CoreLocation.h>
#import <Automator/Automator.h>
#import <SyncServices/SyncServices.h>
#import <DiscRecording/DiscRecording.h>
#import <Quartz/Quartz.h>
#import <InputMethodKit/InputMethodKit.h>
#import <ImageCaptureCore/ImageCaptureCore.h>
#include <stdio.h>
#include <unistd.h>

static void spin(double s) {
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:s]];
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, 0, _IOLBF, 0);
    [NSApplication sharedApplication];
    alarm(60);
    {
        SBApplication *f = [SBApplication applicationWithBundleIdentifier:@"com.apple.finder"];
        printf("ScriptingBridge: application %s, class %s, isRunning answered %d\n", f ? "made" : "nil",
            f ? [NSStringFromClass([f class]) UTF8String] : "-", f ? ([f isRunning] == YES || [f isRunning] == NO) : 0);
    }
    {
        PSClient *c = [PSClient applicationClient];
        NSString *xml =
            @"<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Q</title><link>http://example.com/</link><description>d</description>"
             "<item><title>One</title><link>http://example.com/1</link><description>first</description></item>"
             "<item><title>Two</title><link>http://example.com/2</link><description>second</description></item></channel></rss>";
        NSString *path = @"/tmp/fwq-feed.xml";
        PSFeed *feed;
        [xml writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil];
        feed = [[[PSFeed alloc] initWithData:[NSData dataWithContentsOfFile:path]
                                         URL:[NSURL fileURLWithPath:path]] autorelease];
        printf("PubSub: client %s, feed %s, title %s, entries %lu\n", c ? "yes" : "nil", feed ? "made" : "nil",
            feed ? [[feed title] UTF8String] : "-",
            feed ? (unsigned long)[[[feed entryEnumeratorSortedBy:nil] allObjects] count] : 0UL);
    }
    {
        NSArray *s = [IMService allServices];
        printf("InstantMessage: services answered %s\n", s ? "yes" : "nil");
    }
    {
        IOBluetoothHostController *h = [IOBluetoothHostController defaultController];
        printf("IOBluetooth: default controller answered\n");
        (void)h;
    }
    printf("CoreLocation: locationServicesEnabled answered %d\n",
        [CLLocationManager locationServicesEnabled] == YES || [CLLocationManager locationServicesEnabled] == NO);
    {
        NSError *e = nil;
        AMWorkflow *w = [[AMWorkflow alloc] initWithContentsOfURL:[NSURL fileURLWithPath:@"/tmp/fwq-none.workflow"]
                                                            error:&e];
        printf("Automator: missing workflow -> %s, error %s\n", w ? "made" : "nil", e ? "set" : "nil");
        [w release];
    }
    {
        ISyncManager *m = [ISyncManager sharedManager];
        printf("SyncServices: manager %s, isEnabled answered\n", m ? "yes" : "nil");
        if (m) (void)[m isEnabled];
    }
    {
        NSArray *d = [DRDevice devices];
        printf("DiscRecording: device list %s\n", d ? "answered" : "nil");
    }
    {
        QCComposition *q = [QCComposition compositionWithFile:@"/tmp/fwq-none.qtz"];
        printf("Quartz Composer: missing file -> %s, key %s\n", q ? "made" : "nil",
            [QCCompositionAttributeNameKey UTF8String]);
    }
    printf("InputMethodKit: IMKServer %s\n", NSClassFromString(@"IMKServer") ? "present" : "missing");
    {
        ICDeviceBrowser *b = [[ICDeviceBrowser alloc] init];
        [b setBrowsedDeviceTypeMask:ICDeviceTypeMaskCamera | ICDeviceLocationTypeMaskLocal];
        [b start];
        spin(1);
        printf("ImageCaptureCore: browser started, browsing %d\n", [b isBrowsing]);
        [b stop];
        [b release];
    }
    printf("done\n");
    [pool release];
    return 0;
}
