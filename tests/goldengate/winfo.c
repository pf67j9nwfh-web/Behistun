/* winfo.c: window server facts about window ids (private SkyLight calls): ordered in, alpha, level, spaces.
   clang -o winfo winfo.c -F/System/Library/PrivateFrameworks -framework SkyLight -framework CoreFoundation
   winfo WID... */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
typedef int CGSConnectionID;
extern CGSConnectionID SLSMainConnectionID(void);
extern int SLSWindowIsOrderedIn(CGSConnectionID, uint32_t, bool *);
extern int SLSGetWindowAlpha(CGSConnectionID, uint32_t, float *);
extern int SLSGetWindowLevel(CGSConnectionID, uint32_t, int *);
extern CFArrayRef SLSCopySpacesForWindows(CGSConnectionID, int, CFArrayRef);
extern uint64_t SLSGetActiveSpace(CGSConnectionID);
extern int SLSGetWindowOwner(CGSConnectionID, uint32_t, CGSConnectionID *);
extern int SLSGetWindowTags(CGSConnectionID, uint32_t, uint64_t *, int);

int main(int argc, char **argv) {
    CGSConnectionID c = SLSMainConnectionID();
    printf("active space %llu\n", (unsigned long long)SLSGetActiveSpace(c));
    for (int i = 1; i < argc; i++) {
        uint32_t w = (uint32_t)atoi(argv[i]);
        bool in = 0;
        float a = -1;
        int lv = -999;
        CGSConnectionID o = 0;
        uint64_t tags[2] = {0, 0};
        int r1 = SLSWindowIsOrderedIn(c, w, &in);
        SLSGetWindowAlpha(c, w, &a);
        SLSGetWindowLevel(c, w, &lv);
        SLSGetWindowOwner(c, w, &o);
        int rt = SLSGetWindowTags(c, w, tags, 64);
        int n = w;
        CFNumberRef num = CFNumberCreate(0, kCFNumberIntType, &n);
        CFArrayRef ws = CFArrayCreate(0, (const void **)&num, 1, &kCFTypeArrayCallBacks);
        CFArrayRef sp = SLSCopySpacesForWindows(c, 7, ws);
        {
            extern int SLSWindowIsVisible(CGSConnectionID, uint32_t, bool *);
            bool v = 0;
            int rv = SLSWindowIsVisible(c, w, &v);
            extern int SLSGetWindowBounds(CGSConnectionID, uint32_t, CGRect *);
            CGRect b = {{0, 0}, {0, 0}};
            SLSGetWindowBounds(c, w, &b);
            extern int SLSGetWindowSubLevel(CGSConnectionID, uint32_t);
            printf("wid %u: visible %d (rc %d) bounds %.0f,%.0f %.0fx%.0f sublevel %d\n", w, v, rv, b.origin.x,
                b.origin.y, b.size.width, b.size.height, SLSGetWindowSubLevel(c, w));
        }
        {
            extern CFTypeRef SLSWindowQueryWindows(CGSConnectionID, CFArrayRef, int);
            extern CFTypeRef SLSWindowQueryResultCopyWindows(CFTypeRef);
            extern bool SLSWindowIteratorAdvance(CFTypeRef);
            extern uint64_t SLSWindowIteratorGetAttributes(CFTypeRef), SLSWindowIteratorGetTags(CFTypeRef);
            extern uint32_t SLSWindowIteratorGetParentID(CFTypeRef);
            CFTypeRef q = SLSWindowQueryWindows(c, ws, 1), it = q ? SLSWindowQueryResultCopyWindows(q) : 0;
            if (it && SLSWindowIteratorAdvance(it))
                printf("wid %u: attributes %#llx tags %#llx parent %u\n", w,
                    (unsigned long long)SLSWindowIteratorGetAttributes(it),
                    (unsigned long long)SLSWindowIteratorGetTags(it), SLSWindowIteratorGetParentID(it));
        }
        {
            extern int SLSGetWindowFlushSeed(CGSConnectionID, uint32_t, uint32_t *),
                SLSGetWindowOpacity(CGSConnectionID, uint32_t, bool *),
                SLSGetWindowResolution(CGSConnectionID, uint32_t, double *),
                SLSGetWindowType(CGSConnectionID, uint32_t, int *),
                SLSGetWindowWorkspace(CGSConnectionID, uint32_t, int *),
                SLSGetWindowTransform(CGSConnectionID, uint32_t, CGAffineTransform *),
                SLSWindowIsOnCurrentSpace(CGSConnectionID, uint32_t, bool *),
                SLSGetWindowSharingState(CGSConnectionID, uint32_t, int *);
            uint32_t fs = 0;
            bool opq = 0, cur = 0;
            double res = 0;
            int ty = -1, ws2 = -1, sh = -1;
            CGAffineTransform tf = {0};
            SLSGetWindowFlushSeed(c, w, &fs);
            SLSGetWindowOpacity(c, w, &opq);
            SLSGetWindowResolution(c, w, &res);
            SLSGetWindowType(c, w, &ty);
            SLSGetWindowWorkspace(c, w, &ws2);
            SLSGetWindowTransform(c, w, &tf);
            SLSWindowIsOnCurrentSpace(c, w, &cur);
            SLSGetWindowSharingState(c, w, &sh);
            printf(
                "wid %u: flushseed %u opaque %d resolution %.1f type %d workspace %d oncurrentspace %d sharing %d transform [%.2f %.2f %.2f %.2f %.1f %.1f]\n",
                w, fs, opq, res, ty, ws2, cur, sh, tf.a, tf.b, tf.c, tf.d, tf.tx, tf.ty);
        }
        printf("wid %u: orderedIn %d (rc %d) alpha %.2f level %d owner %d tags %#llx (rc %d) spaces", w, in, r1, a, lv,
            o, (unsigned long long)tags[0], rt);
        if (sp)
            for (CFIndex k = 0; k < CFArrayGetCount(sp); k++) {
                long long v = 0;
                CFNumberGetValue(CFArrayGetValueAtIndex(sp, k), kCFNumberLongLongType, &v);
                printf(" %lld", v);
            }
        printf("\n");
    }
    return 0;
}
