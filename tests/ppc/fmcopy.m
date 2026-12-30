/* fmcopy: NSFileManager copy with its error, and copyfile(3) directly */
#import <Foundation/Foundation.h>
#include <copyfile.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSError *err = nil;
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *d = [NSString stringWithFormat:@"/tmp/fmcopy.%d", getpid()],
             *a = [d stringByAppendingPathComponent:@"a.txt"];
    [fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:&err];
    [@"data" writeToFile:a atomically:YES encoding:NSUTF8StringEncoding error:&err];
    BOOL ok = [fm copyItemAtPath:a toPath:[d stringByAppendingPathComponent:@"b.txt"] error:&err];
    printf("copyItemAtPath %d %s\n", ok, ok ? "" : [[err description] UTF8String]);
    {
        int r = copyfile([a fileSystemRepresentation],
            [[d stringByAppendingPathComponent:@"c.txt"] fileSystemRepresentation], NULL, COPYFILE_ALL);
        printf("copyfile ALL %d errno %d\n", r, r ? errno : 0);
        r = copyfile([a fileSystemRepresentation],
            [[d stringByAppendingPathComponent:@"e.txt"] fileSystemRepresentation], NULL, COPYFILE_DATA);
        printf("copyfile DATA %d errno %d\n", r, r ? errno : 0);
    }
    {
        ok = [fm copyItemAtPath:d toPath:[d stringByAppendingString:@".dir"] error:&err];
        printf("copy directory %d %s\n", ok, ok ? "" : [[err localizedDescription] UTF8String]);
    }
    [fm removeItemAtPath:d error:NULL];
    [fm removeItemAtPath:[d stringByAppendingString:@".dir"] error:NULL];
    [pool release];
    return 0;
}
