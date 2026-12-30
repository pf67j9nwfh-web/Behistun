// speechq: speech synthesis facts, without speaking: Carbon (CountVoices, GetIndVoice, GetVoiceDescription,
// NewSpeechChannel, GetSpeechRate/Pitch, SetSpeechRate, SpeechBusy, TextToPhonemes) and Cocoa
// (NSSpeechSynthesizer voices, default voice attributes, rate). Facts only.
#import <Cocoa/Cocoa.h>
#include <ApplicationServices/ApplicationServices.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, 0, _IONBF, 0);
    short n = 0;
    OSErr e = CountVoices(&n);
    printf("CountVoices err %d some %d\n", e, n > 0);
    VoiceSpec vs;
    VoiceDescription vd;
    e = GetIndVoice(1, &vs);
    printf("GetIndVoice err %d\n", e);
    e = GetVoiceDescription(&vs, &vd, sizeof vd);
    printf("GetVoiceDescription err %d length %ld named %d\n", e, (long)vd.length, vd.name[0] > 0);
    e = GetVoiceDescription(NULL, &vd, sizeof vd);
    printf("default voice description err %d named %d\n", e, vd.name[0] > 0);
    SpeechChannel ch = NULL;
    e = NewSpeechChannel(NULL, &ch);
    printf("NewSpeechChannel err %d chan %d\n", e, ch != NULL);
    Fixed rate = 0, pitch = 0;
    e = GetSpeechRate(ch, &rate);
    printf("GetSpeechRate err %d positive %d\n", e, rate > 0);
    e = SetSpeechRate(ch, 200 << 16);
    GetSpeechRate(ch, &rate);
    printf("SetSpeechRate err %d now %d\n", e, (int)(rate >> 16));
    e = GetSpeechPitch(ch, &pitch);
    printf("GetSpeechPitch err %d positive %d\n", e, pitch > 0);
    printf("SpeechBusy %d\n", SpeechBusy());
    Handle h = NewHandle(0);
    long pb = 0;
    e = TextToPhonemes(ch, "hello", 5, h, &pb);
    printf("TextToPhonemes err %d some %d\n", e, GetHandleSize(h) > 0 && pb > 0);
    DisposeHandle(h);
    e = DisposeSpeechChannel(ch);
    printf("DisposeSpeechChannel err %d\n", e);

    NSArray *voices = [NSSpeechSynthesizer availableVoices];
    printf("availableVoices some %d\n", [voices count] > 0);
    NSString *dv = [NSSpeechSynthesizer defaultVoice];
    printf("defaultVoice %d in list %d\n", dv != nil, [voices containsObject:dv]);
    NSDictionary *a = [NSSpeechSynthesizer attributesForVoice:dv];
    printf("attributes name %d identifier same %d gender %d\n", [a objectForKey:NSVoiceName] != nil,
        [[a objectForKey:NSVoiceIdentifier] isEqual:dv], [a objectForKey:NSVoiceGender] != nil);
    NSSpeechSynthesizer *s = [[NSSpeechSynthesizer alloc] initWithVoice:nil];
    printf("synth %d voice %d speaking %d any speaking %d\n", s != nil, [s voice] != nil, [s isSpeaking],
        [NSSpeechSynthesizer isAnyApplicationSpeaking]);
    [s setRate:180];
    printf("rate %d\n", (int)([s rate] + 0.5));
    printf("phonemes some %d\n", [[s phonemesFromText:@"hello"] length] > 0);
    printf("setVoice bogus %d\n", [s setVoice:@"com.example.novoice"]);
    printf("setVoice Alex %d Victoria %d Fred %d\n", [s setVoice:@"com.apple.speech.synthesis.voice.Alex"],
        [s setVoice:@"com.apple.speech.synthesis.voice.Victoria"],
        [s setVoice:@"com.apple.speech.synthesis.voice.Fred"]);
    printf("voice now Fred %d\n", [[s voice] hasSuffix:@"Fred"]);
    [s release];
    [pool release];
    return 0;
}
