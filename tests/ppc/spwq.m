/* spwq: speech callbacks - words, [[sync]] messages, text-done with a second buffer, done; and NSSpeechSynthesizer's
   willSpeakWord. The volume is 0.
   Build (Snow Leopard): gcc-4.0 -arch ppc -O1 -isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4 -o
   spwq spwq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <unistd.h>
static volatile int words, bad, syncs, done, texts;
static char t1[] = "One two [[sync 0x41424344]] three", t2[] = "four five";

static int in(const char *t, unsigned long p, unsigned n) {
    char b[32] = " ";
    if (p + n > strlen(t) || n > 28 || !n) return 0;
    memcpy(b + 1, t + p, n);
    strcat(b, " ");
    return strstr(" One two three four five ", b) != 0;
}

static pascal void word(SpeechChannel c, long r, unsigned long p, unsigned short n) {
    words++;
    if (r != 77 || !(in(t1, p, n) || in(t2, p, n))) bad++;
}

static pascal void sync_(SpeechChannel c, long r, OSType m) {
    if (m == 'ABCD' && r == 77)
        syncs++;
    else
        bad++;
}

static pascal void fin(SpeechChannel c, long r) {
    done++;
}

static pascal void text(SpeechChannel c, long r, void **next, unsigned long *len, long *flags) {
    if (!texts++) {
        *next = t2;
        *len = strlen(t2);
    } else
        *next = 0;
}

@interface D : NSObject {
  @public
    int n, ok, end;
}
@end
@implementation D

- (void)speechSynthesizer:(NSSpeechSynthesizer *)s willSpeakWord:(NSRange)w ofString:(NSString *)t {
    n++;
    if (NSMaxRange(w) <= [t length] && [@"Seven green bottles" rangeOfString:[t substringWithRange:w]].length) ok++;
}

- (void)speechSynthesizer:(NSSpeechSynthesizer *)s didFinishSpeaking:(BOOL)f {
    end = f ? 1 : 2;
}

@end

int main(void) {
    SpeechChannel c = 0;
    Fixed v = 0;
    int i;
    [NSAutoreleasePool new];
    printf("channel %d", NewSpeechChannel(0, &c));
    printf(", volume %d", SetSpeechInfo(c, soVolume, &v));
    printf(", refcon %d", SetSpeechInfo(c, soRefCon, (void *)77));
    printf(", callbacks %d", SetSpeechInfo(c, soWordCallBack, (void *)NewSpeechWordUPP(word)));
    printf(" %d", SetSpeechInfo(c, soSyncCallBack, (void *)NewSpeechSyncUPP(sync_)));
    printf(" %d", SetSpeechInfo(c, soSpeechDoneCallBack, (void *)NewSpeechDoneUPP(fin)));
    printf(" %d\n", SetSpeechInfo(c, soTextDoneCallBack, (void *)NewSpeechTextDoneUPP((void *)text)));
    printf("speak %d\n", SpeakText(c, t1, strlen(t1)));
    for (i = 0; i < 100 && !done; i++) usleep(100000);
    printf("words %d, wrong %d, sync %d, text done %d, done %d\n", words, bad, syncs, texts, done);
    DisposeSpeechChannel(c);
    D *d = [D new];
    NSSpeechSynthesizer *s = [[NSSpeechSynthesizer alloc] initWithVoice:nil];
    [s setDelegate:d];
    printf("synthesizer %d", [s startSpeakingString:@"[[volm 0]] Seven green bottles"]);
    for (i = 0; i < 100 && !d->end; i++)
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.1]];
    printf(", words %d, right %d, finished %d\n", d->n, d->ok, d->end);
    return 0;
}
