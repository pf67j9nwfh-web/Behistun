/* srhost.m - speech recognition on this Mac for sr.c (the Speech Recognition Manager): its Speech framework
   (SFSpeechRecognizer), loaded at the first use. A recorded file (the SR Manager's canned source) is recognized
   with SFSpeechURLRecognitionRequest; the microphone (the live source) with an AVAudioEngine tap feeding
   SFSpeechAudioBufferRecognitionRequest, an utterance ending when its text has not changed for a moment. Both
   are given the language model's phrases as contextual strings. Results go to the caller's function, on a
   queue of the framework's, as the transcriptions found (best first).
   On-device recognition is used when this Mac has the model for the language; otherwise the Speech framework
   decides (it may use Apple's servers, as Dictation does). PPCX_SR_ONDEVICE=1 insists on on-device,
   PPCX_SR_LOCALE=xx_YY picks the language (default: the user's, else en_US). */
#import <Foundation/Foundation.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

typedef void (*srh_cb)(void *ctx, int final, int n, const char **alts);

static int trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SRLOG") ? 1 : 0;
    return t;
}

static Class cRec, cURLReq, cBufReq, cEngine, cCapture, cSynth;

static int load_frameworks(void) {
    static int done, ok;
    if (done) return ok;
    done = 1;
    dlopen("/System/Library/Frameworks/Speech.framework/Speech", RTLD_LAZY);
    dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY);
    dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_LAZY);
    cRec = NSClassFromString(@"SFSpeechRecognizer");
    cURLReq = NSClassFromString(@"SFSpeechURLRecognitionRequest");
    cBufReq = NSClassFromString(@"SFSpeechAudioBufferRecognitionRequest");
    cEngine = NSClassFromString(@"AVAudioEngine");
    cCapture = NSClassFromString(@"AVCaptureDevice");
    cSynth = NSClassFromString(@"NSSpeechSynthesizer");
    ok = cRec && cURLReq;
    if (trace_on()) fprintf(stderr, "[sr] Speech framework %s\n", ok ? "loaded" : "missing");
    return ok;
}

/* 0 when recognition may be used; negative: not available (no framework, no usage text in the bundle, not allowed) */
static long g_auth = -1;

int srh_status(void) {
    @autoreleasepool {
        NSDictionary *info = [[NSBundle mainBundle] infoDictionary];
        if (!load_frameworks()) return -1;
        if (![info objectForKey:@"NSSpeechRecognitionUsageDescription"]) {
            if (trace_on())
                fprintf(stderr, "[sr] no NSSpeechRecognitionUsageDescription in %s\n",
                    [[[NSBundle mainBundle] bundlePath] UTF8String]);
            return -2;
        }
        if (g_auth != 3) g_auth = ((long (*)(id, SEL))objc_msgSend)((id)cRec, @selector(authorizationStatus));
        /* not determined: ask (macOS shows its prompt), wait at most 60 s */
        if (g_auth == 0) {
            __block long st = -1;
            dispatch_semaphore_t s = dispatch_semaphore_create(0);
            ((void (*)(id, SEL, id))objc_msgSend)((id)cRec, @selector(requestAuthorization:), ^(NSInteger a) {
              st = a;
              dispatch_semaphore_signal(s);
            });
            dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, 60LL * NSEC_PER_SEC));
            g_auth = st;
        }
        if (trace_on()) fprintf(stderr, "[sr] authorization %ld\n", g_auth);
        return g_auth == 3 ? 0 : -3;
    }
}

static id recognizer(void) {
    static id r;
    if (!r) {
        const char *l = getenv("PPCX_SR_LOCALE");
        NSLocale *loc =
            l ? [NSLocale localeWithLocaleIdentifier:[NSString stringWithUTF8String:l]] : [NSLocale currentLocale];
        r = ((id (*)(id, SEL, id))objc_msgSend)([cRec alloc], @selector(initWithLocale:), loc);
        if (!r || !l) {
            if (r && !((BOOL (*)(id, SEL))objc_msgSend)(r, @selector(isAvailable))) r = nil;
        }
        if (!r)
            r = ((id (*)(id, SEL, id))objc_msgSend)(
                [cRec alloc], @selector(initWithLocale:), [NSLocale localeWithLocaleIdentifier:@"en_US"]);
        if (trace_on())
            fprintf(stderr, "[sr] recognizer %s, on-device %d\n",
                r ? [[[r performSelector:@selector(locale)] localeIdentifier] UTF8String] : "none",
                r ? (int)((BOOL (*)(id, SEL))objc_msgSend)(r, @selector(supportsOnDeviceRecognition)) : 0);
    }
    return r;
}

static void setup(id q, const char **ctxs, int nctx) {
    id r = recognizer();
    NSMutableArray *a = [NSMutableArray array];
    int i;
    for (i = 0; i < nctx && i < 100; i++) [a addObject:[NSString stringWithUTF8String:ctxs[i]]];
    [q setValue:a forKey:@"contextualStrings"];
    if (getenv("PPCX_SR_ONDEVICE") || ((BOOL (*)(id, SEL))objc_msgSend)(r, @selector(supportsOnDeviceRecognition)))
        ((void (*)(id, SEL, BOOL))objc_msgSend)(q, @selector(setRequiresOnDeviceRecognition:), YES);
}

static void deliver(id res, srh_cb cb, void *ctx, int final) {
    NSArray *ts = [res valueForKey:@"transcriptions"];
    int n = (int)[ts count], i;
    const char *alts[16];
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) alts[i] = [[[ts objectAtIndex:i] valueForKey:@"formattedString"] UTF8String];
    if (trace_on()) fprintf(stderr, "[sr] %s: '%s' (%d)\n", final ? "final" : "partial", n ? alts[0] : "", n);
    cb(ctx, final, n, alts);
}

@interface SRHTask : NSObject {
  @public
    srh_cb cb;
    void *ctx;
    char **ctxs;
    int nctx;
    id task, req, engine;
    int live, stopped;
    /* gate: whether to listen now (the app in front), looked at 4 times a second */
    int (*gate)(void);
    volatile int active;
    NSString *last;
    double lastAt, startedAt;
    dispatch_source_t timer;
}
@end
@implementation SRHTask

- (void)dealloc {
    int i;
    for (i = 0; i < nctx; i++) free(ctxs[i]);
    free(ctxs);
    [super dealloc];
}

@end

/* Recognizes the speech in an audio file. ctxs: nctx phrases to expect. cb is called with what was heard. A task
   for srh_stop, or 0. */
void *srh_file(const char *path, const char **ctxs, int nctx, srh_cb cb, void *ctx) {
    @autoreleasepool {
        SRHTask *t;
        id q, r = recognizer();
        if (!r) return 0;
        q = [[[cURLReq alloc] initWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]]] autorelease];
        if (!q) return 0;
        setup(q, ctxs, nctx);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(q, @selector(setShouldReportPartialResults:), NO);
        t = [[SRHTask alloc] init];
        t->cb = cb;
        t->ctx = ctx;
        t->task = [[r performSelector:@selector(recognitionTaskWithRequest:resultHandler:)
                           withObject:q
                           withObject:^(id res, NSError *err) {
                             if (t->stopped) return;
                             if (err) {
                                 if (trace_on()) fprintf(stderr, "[sr] file: %s\n", [[err description] UTF8String]);
                                 t->stopped = 1;
                                 cb(ctx, 1, 0, 0);
                                 return;
                             }
                             if ([[res valueForKey:@"final"] boolValue]) {
                                 t->stopped = 1;
                                 deliver(res, cb, ctx, 1);
                             }
                           }] retain];
        return t;
    }
}

/* the microphone: one request per utterance */
static void live_next(SRHTask *t);

/* The end of an utterance: reports it, then the next request starts. */
static void live_finish(SRHTask *t) {
    if (t->last && [t->last length]) {
        const char *a[1] = {[t->last UTF8String]};
        if (trace_on()) fprintf(stderr, "[sr] utterance '%s'\n", a[0]);
        t->cb(t->ctx, 1, 1, a);
    }
    [t->last release];
    t->last = nil;
    if (t->req) [t->req performSelector:@selector(endAudio)];
    if (t->task) {
        [t->task performSelector:@selector(cancel)];
        [t->task release];
        t->task = nil;
    }
    [t->req release];
    t->req = nil;
    if (t->stopped) return;
    if ([NSDate timeIntervalSinceReferenceDate] - t->startedAt > 1) {
        live_next(t);
        return;
    }
    /* it failed at once (no network, no permission): again in a second, not in a loop */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{
      @synchronized(t) {
          if (!t->stopped && !t->req) live_next(t);
      }
    });
}

/* Starts the recognition request for the next utterance. */
static void live_next(SRHTask *t) {
    id r = recognizer();
    const char **c = (const char **)t->ctxs;
    id myreq;
    t->startedAt = [NSDate timeIntervalSinceReferenceDate];
    t->req = [[cBufReq alloc] init];
    myreq = t->req;
    setup(t->req, c, t->nctx);
    ((void (*)(id, SEL, BOOL))objc_msgSend)(t->req, @selector(setShouldReportPartialResults:), YES);
    t->task = [[r performSelector:@selector(recognitionTaskWithRequest:resultHandler:)
                       withObject:t->req
                       withObject:^(id res, NSError *err) {
                         @synchronized(t) {
                             if (t->stopped || t->req != myreq) return; /* (a cancelled utterance's last word) */
                             if (res) {
                                 NSString *s = [[res valueForKey:@"bestTranscription"] valueForKey:@"formattedString"];
                                 if (s && ![s isEqualToString:t->last]) {
                                     [t->last release];
                                     t->last = [s copy];
                                     t->lastAt = [NSDate timeIntervalSinceReferenceDate];
                                 }
                                 if ([[res valueForKey:@"final"] boolValue]) live_finish(t);
                             } else if (err) {
                                 if (trace_on()) fprintf(stderr, "[sr] live: %s\n", [[err description] UTF8String]);
                                 live_finish(t);
                             }
                         }
                       }] retain];
}

/* Listens to the microphone; cb is called for each utterance, while gate says that somebody is listening. A task
   for srh_stop, or 0. */
void *srh_live(const char **ctxs, int nctx, srh_cb cb, void *ctx, int (*gate)(void)) {
    @autoreleasepool {
        SRHTask *t;
        id node, fmt;
        NSError *err = nil;
        int i;
        if (!recognizer() || !cBufReq || !cEngine) return 0;
        if (cCapture) { /* the microphone: macOS asks the user once */
            long a =
                ((long (*)(id, SEL, id))objc_msgSend)(cCapture, @selector(authorizationStatusForMediaType:), @"soun");
            if (a == 0) {
                __block int got = -1;
                dispatch_semaphore_t s = dispatch_semaphore_create(0);
                ((void (*)(id, SEL, id, id))objc_msgSend)(
                    cCapture, @selector(requestAccessForMediaType:completionHandler:), @"soun", ^(BOOL g) {
                      got = g;
                      dispatch_semaphore_signal(s);
                    });
                dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, 60LL * NSEC_PER_SEC));
                a = got == 1 ? 3 : 2;
            }
            if (trace_on()) fprintf(stderr, "[sr] microphone access %ld\n", a);
            if (a != 3) return 0;
        }
        t = [[SRHTask alloc] init];
        t->cb = cb;
        t->ctx = ctx;
        t->live = 1;
        t->gate = gate;
        t->active = gate ? gate() : 1;
        t->nctx = nctx;
        t->ctxs = calloc((size_t)nctx + 1, sizeof(char *));
        for (i = 0; i < nctx; i++) t->ctxs[i] = strdup(ctxs[i]);
        t->engine = [[cEngine alloc] init];
        node = [t->engine performSelector:@selector(inputNode)];
        fmt = ((id (*)(id, SEL, NSUInteger))objc_msgSend)(node, @selector(outputFormatForBus:), 0);
        /* a Mac without a microphone: the tap would raise an exception */
        if (!fmt || ((double (*)(id, SEL))objc_msgSend)(fmt, @selector(sampleRate)) <= 0) {
            if (trace_on()) fprintf(stderr, "[sr] no microphone\n");
            [t->engine release];
            [t release];
            return 0;
        }
        ((void (*)(id, SEL, NSUInteger, unsigned, id, id))objc_msgSend)(
            node, @selector(installTapOnBus:bufferSize:format:block:), 0, 1024, fmt, ^(id buf, id when) {
              @synchronized(t) {
                  if (t->req && !t->stopped && t->active)
                      [t->req performSelector:@selector(appendAudioPCMBuffer:) withObject:buf];
              }
            });
        [t->engine performSelector:@selector(prepare)];
        if (!((BOOL (*)(id, SEL, NSError **))objc_msgSend)(t->engine, @selector(startAndReturnError:), &err)) {
            if (trace_on()) fprintf(stderr, "[sr] audio engine: %s\n", [[err description] UTF8String]);
            [t->engine release];
            [t release];
            return 0;
        }
        @synchronized(t) {
            live_next(t);
        }
        t->timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(0, 0));
        dispatch_source_set_timer(
            t->timer, dispatch_time(DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC), 250 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
        dispatch_source_set_event_handler(t->timer, ^{
          int act = t->gate ? t->gate() : 1;
          /* an utterance ends when its text has not changed for 0.9 s, or the app went to the back */
          @synchronized(t) {
              if (act != t->active && trace_on())
                  fprintf(stderr, "[sr] microphone %s\n",
                      act ? "on (the app is in front)" : "off (the app is in the back)");
              t->active = act;
              if (!t->stopped && t->last && [t->last length] &&
                  (!act || [NSDate timeIntervalSinceReferenceDate] - t->lastAt > 0.9))
                  live_finish(t);
          }
        });
        dispatch_resume(t->timer);
        if (trace_on()) fprintf(stderr, "[sr] listening to the microphone\n");
        return t;
    }
}

void srh_stop(void *h) {
    SRHTask *t = h;
    if (!t) return;
    @synchronized(t) {
        t->stopped = 1;
        if (t->timer) {
            dispatch_source_cancel(t->timer);
            t->timer = 0;
        }
        if (t->engine) {
            ((void (*)(id, SEL, NSUInteger))objc_msgSend)(
                [t->engine performSelector:@selector(inputNode)], @selector(removeTapOnBus:), 0);
            [t->engine performSelector:@selector(stop)];
        }
        if (t->req && t->live) [t->req performSelector:@selector(endAudio)];
        if (t->task) [t->task performSelector:@selector(cancel)];
    }
    /* (the object is left: a late result handler may still look at it) */
}

/* SRSpeakText and friends */
static id g_synth;

void srh_speak(const char *utf8) {
    @autoreleasepool {
        load_frameworks();
        if (!cSynth) return;
        if (!g_synth) g_synth = [[cSynth alloc] init];
        [g_synth performSelector:@selector(startSpeakingString:) withObject:[NSString stringWithUTF8String:utf8]];
    }
}

int srh_speaking(void) {
    return g_synth ? ((BOOL (*)(id, SEL))objc_msgSend)(g_synth, @selector(isSpeaking)) : 0;
}

void srh_stop_speech(void) {
    if (g_synth) [g_synth performSelector:@selector(stopSpeaking)];
}
