/* icq: Internet Config (ICStart, helper and preference lookups, file name mapping) and the Speech
   Synthesis Manager (voices; speech to a file). Prints facts, not machine-specific values. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void helper(ICInstance ic, const char *scheme) {
    Str255 key;
    ICAppSpec spec;
    long sz = sizeof spec;
    ICAttr at;
    OSStatus e;
    char k[64];
    snprintf(k, sizeof k, "Helper\xA5%s", scheme);
    key[0] = strlen(k);
    memcpy(key + 1, k, key[0]);
    memset(&spec, 0, sizeof spec);
    e = ICGetPref(ic, key, &at, &spec, &sz);
    printf("helper %s: %s creator %s\n", scheme, e ? "err" : "ok", (!e && spec.fCreator) ? "set" : "none");
}

static void map(ICInstance ic, const char *name) {
    Str255 n;
    ICMapEntry m;
    OSStatus e;
    n[0] = strlen(name);
    memcpy(n + 1, name, n[0]);
    memset(&m, 0, sizeof m);
    e = ICMapFilename(ic, n, &m);
    printf("map %s: %d type %.4s\n", name, (int)e, e ? "----" : (char *)&m.fileType);
}

int main(void) {
    ICInstance ic;
    OSStatus e = ICStart(&ic, 'BhIc');
    printf("ICStart %d\n", (int)e);
    if (!e) {
        long seed = 0;
        Str255 key;
        ICAttr at;
        char buf[1024];
        long sz;
        printf("seed %s\n", ICGetSeed(ic, &seed) == 0 ? "ok" : "err");
        helper(ic, "http");
        helper(ic, "mailto");
        helper(ic, "ftp");
        map(ic, "a.txt");
        map(ic, "a.jpg");
        map(ic, "a.pdf");
        map(ic, "a.html");
        memcpy(key, "\pEmail", 6);
        sz = sizeof buf;
        e = ICGetPref(ic, key, &at, buf, &sz);
        printf("Email pref %s\n", e == 0 || e == icPrefNotFoundErr ? "answered" : "error");
        memcpy(key, "\pDownloadFolder", 15);
        sz = sizeof buf;
        e = ICGetPref(ic, key, &at, buf, &sz);
        printf("DownloadFolder %d size %s\n", (int)e, sz > 0 ? "some" : "none");
        {
            long cnt = 0;
            printf("count prefs %d %s\n", (int)ICCountPref(ic, &cnt), cnt > 0 ? "some" : "none");
        }
        ICStop(ic);
    }
    {
        short n = 0;
        VoiceSpec vs;
        VoiceDescription vd;
        SpeechChannel ch = 0;
        CFURLRef u;
        OSErr ve = CountVoices(&n);
        printf("CountVoices %d %s\n", ve, n > 0 ? "some" : "none");
        if (n > 0 && !GetIndVoice(1, &vs) && !GetVoiceDescription(&vs, &vd, sizeof vd))
            printf("voice 1 described, name %s\n", vd.name[0] ? "set" : "empty");
        ve = NewSpeechChannel(NULL, &ch);
        printf("NewSpeechChannel %d\n", ve);
        if (!ve) {
            unlink("/tmp/icq-speech.aiff");
            u = CFURLCreateWithFileSystemPath(0, CFSTR("/tmp/icq-speech.aiff"), kCFURLPOSIXPathStyle, false);
            ve = SetSpeechInfo(ch, soOutputToFileWithCFURL, u);
            printf("to file %d\n", ve);
            ve = SpeakText(ch, "Hello from PowerPC", 18);
            printf("SpeakText %d\n", ve);
            {
                int i;
                for (i = 0; i < 200 && SpeechBusy() > 0; i++) usleep(50000);
                printf("busy after %d\n", SpeechBusy() > 0);
            }
            SetSpeechInfo(ch, soOutputToFileWithCFURL, NULL);
            DisposeSpeechChannel(ch);
            CFRelease(u);
            {
                FILE *f = fopen("/tmp/icq-speech.aiff", "rb");
                long fl = 0;
                char h[12] = "";
                if (f) {
                    fread(h, 1, 12, f);
                    fseek(f, 0, SEEK_END);
                    fl = ftell(f);
                    fclose(f);
                }
                printf("aiff file %s, %s\n", f ? "made" : "missing",
                    fl > 1000 && !memcmp(h, "FORM", 4) ? "with sound" : "empty");
            }
        }
    }
    return 0;
}
