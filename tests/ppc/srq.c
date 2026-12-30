/* srq: Speech Recognition Manager setup without listening - open the recognition system, its version, a
   recognizer on the default source, a language model with phrases (SRAddText / SRCountItems / SRGetIndexedItem),
   properties, then close. gcc -arch ppc -O1 -o srq srq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    SRRecognitionSystem sys = NULL;
    SRRecognizer rec = NULL;
    SRLanguageModel lm = NULL;
    OSErr e;
    long n = 0;
    Size sz;
    NumVersion v;
    long g = 0;
    e = Gestalt(gestaltSpeechRecognitionVersion, &g);
    printf("gestalt %d version %s\n", e, g ? "some" : "none");
    e = SROpenRecognitionSystem(&sys, kSRDefaultRecognitionSystemID);
    printf("open system %d\n", e);
    if (e) return 0;
    sz = sizeof v;
    e = SRGetProperty(sys, kSRFeedbackAndListeningModes, &n, &(Size){sizeof n});
    printf("listening modes %d\n", e);
    e = SRNewRecognizer(sys, &rec, kSRDefaultSpeechSource);
    printf("new recognizer %d\n", e);
    e = SRNewLanguageModel(sys, &lm, "<top>", 5);
    printf("new language model %d\n", e);
    if (!e) {
        SRAddText(lm, "open the file", 13, 1);
        SRAddText(lm, "close the window", 16, 2);
        SRAddText(lm, "quit", 4, 3);
        SRCountItems(lm, &n);
        printf("items %ld\n", n);
        {
            SRLanguageObject o = NULL;
            char buf[64];
            Size l = sizeof buf - 1;
            e = SRGetIndexedItem(lm, &o, 1);
            if (!e) {
                e = SRGetProperty(o, kSRSpelling, buf, &l);
                buf[e ? 0 : l] = 0;
                printf("item 2 '%s' (%d)\n", buf, e);
                SRReleaseObject(o);
            }
        }
        if (rec) {
            e = SRSetLanguageModel(rec, lm);
            printf("set language model %d\n", e);
        }
        SRReleaseObject(lm);
    }
    if (rec) SRReleaseObject(rec);
    e = SRCloseRecognitionSystem(sys);
    printf("close %d\n", e);
    return 0;
}
