/* auviewq: Audio Unit editor views, as GarageBand / Logic Express put them up for an effect's "Edit": an Apple
   effect's own Cocoa view (kAudioUnitProperty_CocoaUI -> bundle + factory class -> uiViewForAudioUnit:withSize:)
   and CoreAudioKit's AUGenericView. Views only, in no window; no sound is played.
   gcc -arch ppc -O1 -o auviewq auviewq.m -framework Cocoa -framework AudioUnit -framework CoreAudioKit -framework
   AudioToolbox */
#import <Cocoa/Cocoa.h>
#import <AudioUnit/AudioUnit.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <CoreAudioKit/CoreAudioKit.h>

static AudioUnit open_unit(OSType type, OSType sub) {
    ComponentDescription d = {type, sub, kAudioUnitManufacturer_Apple, 0, 0};
    Component c = FindNextComponent(NULL, &d);
    AudioUnit u = NULL;
    if (!c || OpenAComponent(c, &u)) return NULL;
    if (AudioUnitInitialize(u)) {
        CloseComponent(u);
        return NULL;
    }
    return u;
}

static void cocoa_view(const char *name, AudioUnit u) {
    UInt32 sz = 0;
    Boolean w;
    OSStatus e = AudioUnitGetPropertyInfo(u, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, &sz, &w);
    if (e || sz < sizeof(AudioUnitCocoaViewInfo)) {
        printf("%s: no Cocoa view (%d)\n", name, (int)e);
        return;
    }
    AudioUnitCocoaViewInfo *vi = malloc(sz);
    e = AudioUnitGetProperty(u, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, vi, &sz);
    if (e) {
        printf("%s: CocoaUI %d\n", name, (int)e);
        free(vi);
        return;
    }
    NSURL *url = (NSURL *)vi->mCocoaAUViewBundleLocation;
    NSString *cls = (NSString *)vi->mCocoaAUViewClass[0];
    NSBundle *b = [NSBundle bundleWithPath:[url path]];
    Class fc = [b classNamed:cls];
    id fac = fc ? [[fc alloc] init] : nil;
    NSView *v = [fac conformsToProtocol:@protocol(AUCocoaUIBase)]
                    ? [fac uiViewForAudioUnit:u withSize:NSMakeSize(400, 300)]
                    : nil;
    printf("%s: bundle %s, factory %s, view %s, size %s\n", name, b ? "loaded" : "missing", fc ? "yes" : "no",
        v ? "yes" : "no", v && NSWidth([v frame]) > 10 && NSHeight([v frame]) > 10 ? "sane" : "-");
    [fac release];
    [(id)vi->mCocoaAUViewBundleLocation release];
    [(id)vi->mCocoaAUViewClass[0] release];
    free(vi);
}

static void generic_view(const char *name, AudioUnit u) {
    AUGenericView *g = [[AUGenericView alloc]
        initWithAudioUnit:u
             displayFlags:AUViewTitleDisplayFlag | AUViewPropertiesDisplayFlag | AUViewParametersDisplayFlag];
    NSUInteger n = [[g subviews] count];
    printf("%s: generic view %s, subviews %s, size %s\n", name, g ? "yes" : "no", n > 0 ? "some" : "none",
        g && NSWidth([g frame]) > 10 && NSHeight([g frame]) > 10 ? "sane" : "-");
    [g release];
}

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    n setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];

    struct {
        const char *n;
        OSType t, s;
    } us[] = {
        {"AUDelay", kAudioUnitType_Effect, kAudioUnitSubType_Delay},
        {"AUGraphicEQ", kAudioUnitType_Effect, kAudioUnitSubType_GraphicEQ},
        {"AUMatrixReverb", kAudioUnitType_Effect, kAudioUnitSubType_MatrixReverb},
        {"AUDynamicsProcessor", kAudioUnitType_Effect, kAudioUnitSubType_DynamicsProcessor},
        {"AUBandpass", kAudioUnitType_Effect, kAudioUnitSubType_BandPassFilter},
    };

    int i;
    for (i = 0; i < 5; i++) {
        AudioUnit u = open_unit(us[i].t, us[i].s);
        if (!u) {
            printf("%s: not opened\n", us[i].n);
            continue;
        }
        cocoa_view(us[i].n, u);
        generic_view(us[i].n, u);
        CloseComponent(u);
    }
    printf("done\n");
    [p release];
    return 0;
}
