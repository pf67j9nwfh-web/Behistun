/* snq: where a system sound gets lost - AudioFile, ExtAudioFile, NSSound by name, by file, by data,
   unfiltered types, AudioServices system sound IDs. Nothing is played. Facts only. */
#import <Cocoa/Cocoa.h>
#import <AudioToolbox/AudioToolbox.h>
#include <stdio.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSString *p = @"/System/Library/Sounds/Ping.aiff";
    NSURL *u = [NSURL fileURLWithPath:p];
    AudioFileID af = 0;
    ExtAudioFileRef ef = 0;
    OSStatus e;
    SystemSoundID sid = 0;
    UInt32 sz;
    AudioStreamBasicDescription d;
    e = AudioFileOpenURL((CFURLRef)u, fsRdPerm, 0, &af);
    printf("AudioFileOpenURL %d\n", (int)e);
    if (!e) {
        sz = sizeof d;
        e = AudioFileGetProperty(af, kAudioFilePropertyDataFormat, &sz, &d);
        printf("  format %d %.4s %d ch %d bits\n", (int)e, (char *)&d.mFormatID, (int)d.mChannelsPerFrame,
            (int)d.mBitsPerChannel);
        AudioFileClose(af);
    }
    e = ExtAudioFileOpenURL((CFURLRef)u, &ef);
    printf("ExtAudioFileOpenURL %d\n", (int)e);
    if (!e) ExtAudioFileDispose(ef);
    printf("unfiltered types include aiff %d\n", [[NSSound soundUnfilteredFileTypes] containsObject:@"aiff"]);
    printf("NSSound file %d\n", [[[NSSound alloc] initWithContentsOfFile:p byReference:YES] autorelease] != nil);
    printf("NSSound file copy %d\n", [[[NSSound alloc] initWithContentsOfFile:p byReference:NO] autorelease] != nil);
    printf("NSSound data %d\n", [[[NSSound alloc] initWithData:[NSData dataWithContentsOfFile:p]] autorelease] != nil);
    printf(
        "NSSound named Ping %d Basso %d\n", [NSSound soundNamed:@"Ping"] != nil, [NSSound soundNamed:@"Basso"] != nil);
    e = AudioServicesCreateSystemSoundID((CFURLRef)u, &sid);
    printf("system sound id %d\n", (int)e);
    if (!e) AudioServicesDisposeSystemSoundID(sid);
    [pool release];
    return 0;
}
