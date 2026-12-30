/* lmq: Speech Recognition Manager language objects without listening - words, phrases, paths and models with
   refcons and flags, their properties (spelling, type, refcon, optional, enabled, repeatable, rejectable,
   rejection level), counting, indexed get / set / remove, change, empty, references; written into a handle
   (10.6's 'fllm' format) and a data file and read back, walked. gcc -arch ppc -O1 -o lmq lmq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static SRRecognitionSystem sys;

static void walk(SRLanguageObject o, int d) {
    OSType t = 0;
    Size len = sizeof t;
    char sp[256];
    long rc = 0, n = 0, i;
    Boolean opt = 0, en = 0, rep = 0, rej = 0;
    UInt16 lvl = 0;
    SRGetProperty(o, kSRLMObjType, &t, &len);
    len = sizeof sp - 1;
    if (SRGetProperty(o, kSRSpelling, sp, &len)) len = 0;
    sp[len] = 0;
    len = sizeof rc;
    SRGetProperty(o, kSRRefCon, &rc, &len);
    len = 1;
    SRGetProperty(o, kSROptional, &opt, &len);
    len = 1;
    SRGetProperty(o, kSREnabled, &en, &len);
    len = 1;
    SRGetProperty(o, kSRRepeatable, &rep, &len);
    len = 1;
    SRGetProperty(o, kSRRejectable, &rej, &len);
    len = 2;
    SRGetProperty(o, kSRRejectionLevel, &lvl, &len);
    printf("%*s%.4s '%s' refcon %ld opt %d en %d rep %d rej %d level %u\n", d * 2, "", (char *)&t, sp, rc, opt, en, rep,
        rej, lvl);
    if (t != kSRWordType && !SRCountItems(o, &n))
        for (i = 0; i < n; i++) {
            SRLanguageObject s;
            if (!SRGetIndexedItem(o, &s, i)) {
                walk(s, d + 1);
                SRReleaseObject(s);
            }
        }
}

static void hexdump(Handle h) {
    long n = GetHandleSize(h), i;
    for (i = 0; i < n; i++) printf("%02x%s", (unsigned char)(*h)[i], i % 32 == 31 || i == n - 1 ? "\n" : " ");
}

int main(void) {
    SRLanguageModel lm, nums, back;
    SRPath path;
    SRPhrase ph;
    SRWord w;
    long rc, n;
    OSErr e;
    Handle h;
    Size len;
    char sp[64];
    printf("open %d\n", SROpenRecognitionSystem(&sys, kSRDefaultRecognitionSystemID));
    SRNewLanguageModel(sys, &lm, "<top>", 5);
    SRAddText(lm, "yes", 3, 1);
    SRAddText(lm, "no thanks", 9, 2);
    SRNewLanguageModel(sys, &nums, "<n>", 3);
    SRAddText(nums, "one", 3, 11);
    SRAddText(nums, "two", 3, 12);
    SRNewPath(sys, &path);
    SRNewPhrase(sys, &ph, "set to", 6);
    SRAddLanguageObject(path, ph);
    SRReleaseObject(ph);
    SRAddLanguageObject(path, nums);
    SRNewWord(sys, &w, "please", 6);
    {
        Boolean t = 1;
        SRSetProperty(w, kSROptional, &t, 1);
        SRSetProperty(w, kSRRepeatable, &t, 1);
    }
    SRAddLanguageObject(path, w);
    SRReleaseObject(w);
    rc = 4;
    SRSetProperty(path, kSRRefCon, &rc, sizeof rc);
    SRAddLanguageObject(lm, path);
    {
        Boolean t = 1;
        UInt16 l = 70;
        SRSetProperty(lm, kSRRejectable, &t, 1);
        SRSetProperty(lm, kSRRejectionLevel, &l, 2);
    }
    {
        Boolean f = 0;
        SRSetProperty(nums, kSREnabled, &f, 1);
    }
    walk(lm, 0);
    SRCountItems(lm, &n);
    printf("count %ld\n", n);
    e = SRGetIndexedItem(lm, &w, 9);
    printf("index 9: %d\n", e);
    e = SRCountItems(w = 0, &n);
    printf("count of nothing: %d\n", e);
    {
        SRWord x;
        SRNewWord(sys, &x, "please", 6);
        e = SRCountItems(x, &n);
        printf("count of a word: %d\n", e);
        len = 2;
        e = SRGetProperty(x, kSRSpelling, sp, &len);
        printf("spelling into 2 bytes: %d len %ld\n", e, (long)len);
        SRChangeLanguageObject(x, "thanks", 6);
        len = sizeof sp;
        SRGetProperty(x, kSRSpelling, sp, &len);
        sp[len] = 0;
        printf("changed '%s'\n", sp);
        e = SRSetIndexedItem(lm, x, 0);
        printf("set item 0: %d\n", e);
        SRReleaseObject(x);
    }
    e = SRRemoveIndexedItem(lm, 1);
    printf("remove item 1: %d\n", e);
    {
        SRLanguageModel r;
        SRGetReference(lm, &r);
        printf("reference same %d\n", r == lm);
        SRReleaseObject(r);
    }
    walk(lm, 0);
    h = NewHandle(0);
    e = SRPutLanguageObjectIntoHandle(lm, h);
    printf("into handle %d, header %.4s %s\n", e, *h + 4, GetHandleSize(h) > 200 ? "and more than 200 bytes" : "short");
    e = SRNewLanguageObjectFromHandle(sys, &back, h);
    printf("from handle %d\n", e);
    if (!e) {
        walk(back, 1);
        SRReleaseObject(back);
    }
    {
        FSRef dir, f;
        short ref;
        UniChar u[] = {'l', 'm', 'q', '.', 'l', 'm'};
        HFSUniStr255 df;
        unlink("/tmp/lmq.lm");
        FSPathMakeRef((const UInt8 *)"/tmp", &dir, NULL);
        FSCreateFileUnicode(&dir, 6, u, 0, NULL, &f, NULL);
        FSGetDataForkName(&df);
        FSOpenFork(&f, df.length, df.unicode, fsRdWrPerm, &ref);
        e = SRPutLanguageObjectIntoDataFile(nums, ref);
        printf("into data file %d\n", e);
        e = SRPutLanguageObjectIntoDataFile(lm, ref);
        printf("second into data file %d\n", e);
        SetFPos(ref, fsFromStart, 0);
        e = SRNewLanguageObjectFromDataFile(sys, &back, ref);
        printf("from data file %d\n", e);
        if (!e) {
            walk(back, 1);
            SRReleaseObject(back);
        }
        e = SRNewLanguageObjectFromDataFile(sys, &back, ref);
        printf("second from data file %d\n", e);
        if (!e) {
            len = sizeof sp;
            SRGetProperty(back, kSRSpelling, sp, &len);
            sp[len] = 0;
            printf("  name '%s'\n", sp);
            SRReleaseObject(back);
        }
        FSCloseFork(ref);
        unlink("/tmp/lmq.lm");
    }
    SetHandleSize(h, 8);
    memcpy(*h, "garbage!", 8);
    e = SRNewLanguageObjectFromHandle(sys, &back, h);
    printf("garbage handle %d\n", e);
    e = SREmptyLanguageObject(lm);
    SRCountItems(lm, &n);
    printf("emptied %d count %ld\n", e, n);
    SRReleaseObject(nums);
    SRReleaseObject(path);
    SRReleaseObject(lm);
    DisposeHandle(h);
    printf("close %d\n", SRCloseRecognitionSystem(sys));
    return 0;
}
