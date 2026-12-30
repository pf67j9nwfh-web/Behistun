/* srq2: the Speech Recognition Manager recognizing recorded speech - a recognizer on the canned 22 kHz source
   (kSRCanned22kHzSpeechSource) reading AIFF files beside this program (srq2-*.aiff, spoken by "say"), a language
   model of commands (phrases with refcons, a path with an embedded number model, an optional word), results
   delivered by callback and by Apple Event, each result's text, its language model parse (types, spellings,
   refcons), and rejection (a rejectable model, the rejected word given a refcon). srq2 [file.aiff...] (default: the
   three files); srq2 live SECONDS: the microphone. gcc -arch ppc -O1 -o srq2 srq2.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <libgen.h>
#include <unistd.h>
#include <stdlib.h>

static SRRecognitionSystem sys;
static int g_done, g_begin;
static SRRecognitionResult g_result;
static OSErr g_status;

static void show(SRLanguageObject o, int depth) {
    OSType t = 0;
    Size len = sizeof t;
    char sp[256];
    long rc = 0, n = 0, i;
    Boolean opt = 0;
    SRGetProperty(o, kSRLMObjType, &t, &len);
    len = sizeof sp - 1;
    if (SRGetProperty(o, kSRSpelling, sp, &len)) len = 0;
    sp[len] = 0;
    len = sizeof rc;
    SRGetProperty(o, kSRRefCon, &rc, &len);
    len = 1;
    SRGetProperty(o, kSROptional, &opt, &len);
    printf("%*s%.4s '%s' refcon %ld%s\n", depth * 2, "", (char *)&t, sp, rc, opt ? " optional" : "");
    if (t != kSRWordType && !SRCountItems(o, &n))
        for (i = 0; i < n; i++) {
            SRLanguageObject s;
            if (!SRGetIndexedItem(o, &s, i)) {
                show(s, depth + 1);
                SRReleaseObject(s);
            }
        }
}

static void report(void) {
    printf("result status %d\n", g_status);
    if (g_result) {
        char text[256];
        Size len = sizeof text - 1;
        SRLanguageModel lm = 0;
        if (!SRGetProperty(g_result, kSRTEXTFormat, text, &len)) {
            text[len] = 0;
            printf("text '%s'\n", text);
        }
        len = sizeof lm;
        if (!SRGetProperty(g_result, kSRLanguageModelFormat, &lm, &len) && lm) {
            show(lm, 1);
            SRReleaseObject(lm);
        }
        SRReleaseObject(g_result);
        g_result = 0;
    }
}

static pascal void cb(SRCallBackStruct *p) {
    if (p->what == kSRNotifyRecognitionBeginning) {
        g_begin++;
        SRContinueRecognition(p->instance);
        return;
    }
    if (p->what == kSRNotifyRecognitionDone) {
        g_status = p->status;
        g_result = (SRRecognitionResult)p->message;
        g_done = 1;
    }
}

static pascal OSErr ae(const AppleEvent *ev, AppleEvent *reply, SRefCon ref) {
    DescType t;
    Size n;
    SRRecognizer r = 0;
    short st = 0;
    AEGetParamPtr(ev, keySRSpeechStatus, typeSInt16, &t, &st, sizeof st, &n);
    AEGetParamPtr(ev, keySRRecognizer, typeSRRecognizer, &t, &r, sizeof r, &n);
    g_status = st;
    if (AEGetParamPtr(ev, keySRSpeechResult, typeSRSpeechResult, &t, &g_result, sizeof g_result, &n)) g_result = 0;
    g_done = 1;
    return noErr;
}

static SRLanguageModel build(void) {
    SRLanguageModel top, nums;
    SRPath path;
    SRPhrase ph;
    SRWord w;
    SRNewLanguageModel(sys, &top, "<commands>", 10);
    SRAddText(top, "open the file", 13, 1);
    SRAddText(top, "close the window", 16, 2);
    SRAddText(top, "quit", 4, 3);
    SRNewLanguageModel(sys, &nums, "<number>", 8);
    SRAddText(nums, "one", 3, 11);
    SRAddText(nums, "two", 3, 12);
    SRAddText(nums, "three", 5, 13);
    SRNewPath(sys, &path);
    SRNewPhrase(sys, &ph, "set the volume to", 17);
    SRAddLanguageObject(path, ph);
    SRReleaseObject(ph);
    SRAddLanguageObject(path, nums);
    SRReleaseObject(nums);
    SRNewWord(sys, &w, "please", 6);
    {
        Boolean t = 1;
        SRSetProperty(w, kSROptional, &t, 1);
    }
    SRAddLanguageObject(path, w);
    SRReleaseObject(w);
    {
        long rc = 4;
        SRSetProperty(path, kSRRefCon, &rc, sizeof rc);
    }
    SRAddLanguageObject(top, path);
    SRReleaseObject(path);
    /* something else heard: the rejected word */
    {
        Boolean t = 1;
        SRSetProperty(top, kSRRejectable, &t, 1);
    }
    return top;
}

static int g_live;

static void listen(const char *file, int bycallback) {
    SRRecognizer rec;
    OSErr e;
    CFURLRef u = 0;
    SRLanguageModel lm = build();
    long n = 0;
    int k;
    e = SRNewRecognizer(sys, &rec, g_live ? kSRDefaultSpeechSource : kSRCanned22kHzSpeechSource);
    printf("== %s by %s: recognizer %d\n", g_live ? "the microphone" : strrchr(file, '/') + 1,
        bycallback ? "callback" : "Apple Event", e);
    if (e) {
        SRReleaseObject(lm);
        return;
    }
    SRCountItems(lm, &n);
    printf("model items %ld\n", n);
    if (!g_live) {
        u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)file, strlen(file), false);
        e = SRSetProperty(rec, kSRReadAudioURL, &u, sizeof u);
        printf("audio URL %d\n", e);
    }
    e = SRSetLanguageModel(rec, lm);
    printf("set language model %d\n", e);
    {
        long fl = kSRNotifyRecognitionBeginning | kSRNotifyRecognitionDone;
        SRSetProperty(rec, kSRNotificationParam, &fl, sizeof fl);
    }
    if (bycallback) {
        SRCallBackParam p = {NewSRCallBackUPP(cb), 0};
        SRSetProperty(rec, kSRCallBackParam, &p, sizeof p);
    }
    g_done = 0;
    g_begin = 0;
    g_result = 0;
    e = SRStartListening(rec);
    printf("start listening %d\n", e);
    for (k = 0; k < (g_live ? g_live * 10 : 300) && !g_done && !e; k++) RunCurrentEventLoop(0.1);
    printf("done %d%s\n", g_done, g_begin ? ", beginning notified" : "");
    if (g_done) report();
    SRStopListening(rec);
    SRReleaseObject(lm);
    SRReleaseObject(rec);
    if (u) CFRelease(u);
}

int main(int argc, char **argv) {
    OSErr e;
    char dir[1024], f[1100];
    int i;
    static const char *def[] = {"srq2-open.aiff", "srq2-volume.aiff", "srq2-banana.aiff"};
    snprintf(dir, sizeof dir, "%s", argv[0]);
    snprintf(dir, sizeof dir, "%s", dirname(dir));
    AEInstallEventHandler(kAESpeechSuite, kAESpeechDone, NewAEEventHandlerUPP(ae), 0, false);
    e = SROpenRecognitionSystem(&sys, kSRDefaultRecognitionSystemID);
    printf("open system %d\n", e);
    if (e) return 0;
    {
        short m = kSRNoFeedbackNoListenModes;
        SRSetProperty(sys, kSRFeedbackAndListeningModes, &m, sizeof m);
    }
    {
        SRWord rw = 0;
        Size len = sizeof rw;
        long rc = 99;
        if (!SRGetProperty(sys, kSRRejectedWord, &rw, &len) && rw) {
            SRSetProperty(rw, kSRRefCon, &rc, sizeof rc);
            SRReleaseObject(rw);
            printf("rejected word refcon set\n");
        }
    }
    /* srq2 live SECONDS */
    if (argc > 2 && !strcmp(argv[1], "live")) {
        g_live = atoi(argv[2]);
        listen("", 1);
        SRCloseRecognitionSystem(sys);
        return 0;
    }
    for (i = 0; i < (argc > 1 ? argc - 1 : 3); i++) {
        if (argc > 1)
            snprintf(f, sizeof f, "%s", argv[i + 1]);
        else
            snprintf(f, sizeof f, "%s/%s", dir, def[i]);
        listen(f, i != 1);
    }
    e = SRCloseRecognitionSystem(sys);
    printf("close %d\n", e);
    return 0;
}
