/* phon.c - TextToPhonemes on the default voice (ppcx test) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    SpeechChannel ch;
    Handle h = NewHandle(0);
    long n = 0;
    OSErr e;
    const char *t = "Hello world";
    e = NewSpeechChannel(NULL, &ch);
    printf("NewSpeechChannel %d\n", (int)e);
    if (e) return 1;
    e = TextToPhonemes(ch, t, strlen(t), h, &n);
    printf(
        "TextToPhonemes %d: %ld bytes, handle %ld: %.*s\n", (int)e, n, (long)GetHandleSize(h), (int)n, n > 0 ? *h : "");
    DisposeSpeechChannel(ch);
    return 0;
}
