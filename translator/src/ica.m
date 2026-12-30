/* Image Capture: digital cameras, phones and card readers for the guest's ICA calls (svc.c answers for the device list
   itself when there are none). 10.6's framework asks Image Capture Extension and its device modules, which are not
   here; this Mac's ImageCaptureCore finds the cameras and reads them; it answers on the main queue, which the guest's
   main thread serves while it waits (cgs_mainrl_drain), and here while a call waits (ica_wait). A camera, its folders
   and its files are ICA objects with the properties and dictionaries applications import with (iPhoto, Image Capture,
   GraphicConverter): name, size, date, picture size, thumbnail, data; ICADownloadFile, deletion after it, and cameras
   plugged in or removed (kICAEventDeviceAdded, -Removed) on the guest's main run loop. A phone gives its pictures only
   once it is unlocked and trusts this Mac. Scanners are not offered: the ICAScanner calls answer as without one (a
   scanner's own TWAIN software reaches it through hidold_usb.h). PPCX_NO_CAMERAS=1: no camera, as before; PPCX_ICALOG=1
   logs; PPCX_ICAFOLDER=path: that folder stands for a camera. */
#import <Foundation/Foundation.h>
#import <ImageCaptureCore/ImageCaptureCore.h>
#import <ImageIO/ImageIO.h>
#include <mach/mach.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/time.h>
#include "ppcx.h"

void hook_skip(ga_t v);
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);
#define ICA_DEVLIST 0x49434c31u

static int ica_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_ICALOG") != 0;
    return v;
}

#define ILOG(...)                                    \
    do {                                             \
        if (ica_log()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

extern volatile int g_mainrl_pending;

/* wait for the semaphore, the main queue being served meanwhile */
static void ica_wait(dispatch_semaphore_t s, double secs) {
    double end = CFAbsoluteTimeGetCurrent() + secs;
    int m = pthread_main_np();
    while (dispatch_semaphore_wait(s, m ? DISPATCH_TIME_NOW : dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC)) &&
           CFAbsoluteTimeGetCurrent() < end) {
        if (m)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
        else
            g_mainrl_pending = 1;
    }
}

/* ---- the objects ---- */
enum { N_CAMERA = 1, N_DIR, N_FILE };

@interface ICANode : NSObject
@property int kind, idx;
@property(weak) ICANode *parent;
@property(strong) NSMutableArray<ICANode *> *kids;
@property(copy) NSString *name, *path;
@property long long size;
@property int w, h;
@property(strong) NSDate *date;
@property(strong) ICCameraDevice *cam;
@property(strong) ICCameraItem *item;
@property BOOL ready, gone;
@property u32 refcon;
@property(strong) NSData *data;
@end
@implementation ICANode
@end
static NSMutableArray<ICANode *> *g_nodes; /* by index; never shortened: a guest may still name one */
static NSMutableArray<ICANode *> *g_cams;
#define OBJ(i) (0x43000000u | (u32)(i))

static ICANode *node_new(int kind, ICANode *parent, NSString *name) { /* @synchronized (g_nodes) */
    ICANode *n = [ICANode new];
    n.kind = kind;
    n.parent = parent;
    n.name = name ?: @"";
    n.kids = [NSMutableArray new];
    n.idx = (int)g_nodes.count;
    [g_nodes addObject:n];
    [parent.kids addObject:n];
    return n;
}

static ICANode *node_of(u32 o) {
    ICANode *n = nil;
    if ((o & ~(reg_t)0xffffffu) == 0x43000000u) @synchronized(g_nodes) {
            if ((o & 0xffffff) < g_nodes.count) n = g_nodes[o & 0xffffff];
        }
    return n.gone ? nil : n;
}

static int is_media(NSString *n) {
    static NSSet *s;
    if (!s)
        s = [NSSet setWithArray:@[
            @"jpg", @"jpeg", @"heic", @"png", @"tif", @"tiff", @"gif", @"bmp", @"crw", @"cr2", @"cr3", @"nef", @"arw",
            @"dng", @"orf", @"raf", @"rw2", @"pef", @"srw"
        ]];
    return [s containsObject:n.pathExtension.lowercaseString];
}

static int is_movie(NSString *n) {
    return [@[ @"mov", @"mp4", @"avi", @"m4v", @"mpg", @"mts", @"3gp" ] containsObject:n.pathExtension.lowercaseString];
}

static u32 fourcc(const char *s) {
    return (u32)(u8)s[0] << 24 | (u32)(u8)s[1] << 16 | (u32)(u8)s[2] << 8 | (u8)s[3];
}

static u32 node_type(ICANode *n) {
    return n.kind == N_CAMERA ? fourcc("icdv") : n.kind == N_DIR ? fourcc("dire") : fourcc("file");
}

static u32 node_sub(ICANode *n) {
    return n.kind == N_CAMERA ? fourcc("cmra")
           : n.kind == N_DIR  ? 0
           : is_media(n.name) ? fourcc("imag")
           : is_movie(n.name) ? fourcc("moov")
           : [@[ @"wav", @"aif", @"aiff", @"mp3", @"m4a" ] containsObject:n.name.pathExtension.lowercaseString]
               ? fourcc("audo")
               : fourcc("othe");
}

/* ---- events for the guest: { type, camera } on its main run loop ---- */
static struct {
    u32 type, obj;
} g_iev[64];

static int g_nevents;
static mach_port_t g_iport;

/* arr: ICARegisterForEventNotification's kind */
static struct {
    ga_t pb;
    u32 proc, arr, obj, type;
} g_ireg[32];

static void ica_event(const char *type, ICANode *n) {
    @synchronized(g_nodes) {
        if (!g_iport || g_nevents >= 64) return;
        g_iev[g_nevents].type = fourcc(type);
        g_iev[g_nevents++].obj = OBJ(n.idx);
    }
    mach_msg_header_t h = {MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0), sizeof h, g_iport, 0, 0, 0x49434145};
    mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, 0, 0, 0);
}

/* ---- this Mac's cameras ---- */
@interface ICAHost : NSObject <ICDeviceBrowserDelegate, ICCameraDeviceDelegate, ICCameraDeviceDownloadDelegate>
@end
static ICDeviceBrowser *g_browser;
static dispatch_semaphore_t g_found;
static volatile int g_enumerated;

static ICANode *cam_node(ICDevice *d) {
    @synchronized(g_nodes) {
        for (ICANode *n in g_cams)
            if (n.cam == d) return n;
    }
    return nil;
}

static void items_in(ICANode *parent, NSArray *items) {
    for (ICCameraItem *i in items) {
        ICANode *n;
        if ([i isKindOfClass:NSClassFromString(@"ICCameraFolder")]) {
            n = node_new(N_DIR, parent, i.name);
            n.item = i;
            items_in(n, ((ICCameraFolder *)i).contents);
        } else {
            ICCameraFile *f = (ICCameraFile *)i;
            n = node_new(N_FILE, parent, i.name);
            n.item = i;
            n.size = f.fileSize;
            n.w = (int)f.width;
            n.h = (int)f.height;
            n.date = f.creationDate;
        }
    }
}

@implementation ICAHost

- (void)deviceBrowser:(ICDeviceBrowser *)b didAddDevice:(ICDevice *)d moreComing:(BOOL)m {
    ILOG("[ica] %s found\n", d.name.UTF8String);
    if ([d isKindOfClass:NSClassFromString(@"ICCameraDevice")]) {
        ICANode *n;
        @synchronized(g_nodes) {
            n = node_new(N_CAMERA, nil, d.name);
            n.cam = (ICCameraDevice *)d;
            [g_cams addObject:n];
        }
        d.delegate = self;
        [d requestOpenSession];
        ica_event("edea", n);
    }
}

- (void)deviceBrowser:(ICDeviceBrowser *)b didRemoveDevice:(ICDevice *)d moreGoing:(BOOL)m {
    [self didRemoveDevice:d];
}

- (void)didRemoveDevice:(ICDevice *)d {
    ICANode *n = cam_node(d);
    if (!n) return;
    ILOG("[ica] %s gone\n", d.name.UTF8String);
    @synchronized(g_nodes) {
        [g_cams removeObject:n];
        for (ICANode *k in g_nodes) {
            ICANode *p = k;
            while (p.parent) p = p.parent;
            if (p == n) k.gone = YES;
        }
    }
    ica_event("eder", n);
}

- (void)deviceBrowserDidEnumerateLocalDevices:(ICDeviceBrowser *)b {
    if (!g_enumerated) {
        g_enumerated = 1;
        dispatch_semaphore_signal(g_found);
    }
}

- (void)device:(ICDevice *)d didOpenSessionWithError:(NSError *)e {
    ILOG("[ica] session: %s\n", e ? e.localizedDescription.UTF8String : "open");
    if (e) cam_node(d).ready = YES;
}

- (void)device:(ICDevice *)d didCloseSessionWithError:(NSError *)e {
}

- (void)deviceDidBecomeReadyWithCompleteContentCatalog:(ICCameraDevice *)d {
    ICANode *n = cam_node(d);
    if (!n) return;
    @synchronized(g_nodes) {
        [n.kids removeAllObjects];
        items_in(n, d.contents);
    }
    n.ready = YES;
    ILOG("[ica] %s ready, %lu files\n", d.name.UTF8String, (unsigned long)d.mediaFiles.count);
}

- (void)cameraDevice:(ICCameraDevice *)c didAddItems:(NSArray *)a {
}

- (void)cameraDevice:(ICCameraDevice *)c didRemoveItems:(NSArray *)a {
}

- (void)cameraDevice:(ICCameraDevice *)c didRenameItems:(NSArray *)a {
}

- (void)cameraDeviceDidChangeCapability:(ICCameraDevice *)c {
}

- (void)cameraDevice:(ICCameraDevice *)c didReceivePTPEvent:(NSData *)e {
}

- (void)cameraDevice:(ICCameraDevice *)c
    didReceiveThumbnail:(CGImageRef)t
                forItem:(ICCameraItem *)i
                  error:(NSError *)e {
}

- (void)cameraDevice:(ICCameraDevice *)c
    didReceiveMetadata:(NSDictionary *)t
               forItem:(ICCameraItem *)i
                 error:(NSError *)e {
}

- (void)cameraDeviceDidRemoveAccessRestriction:(ICDevice *)d {
    ILOG("[ica] unlocked\n");
}

- (void)cameraDeviceDidEnableAccessRestriction:(ICDevice *)d {
    ILOG("[ica] locked\n");
    cam_node(d).ready = YES;
}

@end
static ICAHost *g_host;

static void folder_in(ICANode *parent, NSString *path) {
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSString *e in [[fm contentsOfDirectoryAtPath:path error:nil] sortedArrayUsingSelector:@selector(compare:)]) {
        NSString *p = [path stringByAppendingPathComponent:e];
        NSDictionary *a = [fm attributesOfItemAtPath:p error:nil];
        ICANode *n;
        if ([e hasPrefix:@"."]) continue;
        n = node_new([a.fileType isEqual:NSFileTypeDirectory] ? N_DIR : N_FILE, parent, e);
        n.path = p;
        if (n.kind == N_DIR) {
            folder_in(n, p);
            continue;
        }
        n.size = (long long)a.fileSize;
        n.date = a.fileModificationDate;
        CGImageSourceRef s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:p], NULL);
        NSDictionary *q = s ? CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(s, 0, NULL)) : nil;
        n.w = [q[(id)kCGImagePropertyPixelWidth] intValue];
        n.h = [q[(id)kCGImagePropertyPixelHeight] intValue];
        if (s) CFRelease(s);
    }
}

/* Starts looking for cameras and scanners with ImageCaptureCore, once. PPCX_ICAFOLDER=DIR: that folder is shown as
   a camera. */
static void ica_start(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      const char *f = getenv("PPCX_ICAFOLDER");
      g_nodes = [NSMutableArray new];
      g_cams = [NSMutableArray new];
      [g_nodes addObject:[ICANode new]];
      g_nodes[0].gone = YES;
      g_found = dispatch_semaphore_create(0);
      if (f && *f) @synchronized(g_nodes) {
              NSString *p = @(f);
              ICANode *n = node_new(N_CAMERA, nil, p.lastPathComponent);
              n.path = p;
              n.ready = YES;
              [g_cams addObject:n];
              folder_in(n, p);
          }
      if (getenv("PPCX_NO_CAMERAS") || f) return;
      /* (only when asked: every program would load it) */
      if (!dlopen("/System/Library/Frameworks/ImageCaptureCore.framework/ImageCaptureCore", RTLD_LAZY)) return;
      g_host = [ICAHost new];
      g_browser = [NSClassFromString(@"ICDeviceBrowser") new];
      g_browser.delegate = g_host;
      g_browser.browsedDeviceTypeMask = (ICDeviceTypeMask)(ICDeviceTypeMaskCamera | ICDeviceLocationTypeMaskLocal);
      [g_browser start];
      /* (cameras plugged in or removed while the program waits for events) */
      [NSThread detachNewThreadWithBlock:^{
        for (;;) {
            usleep(500000);
            g_mainrl_pending = 1;
        }
      }];
      ica_wait(g_found, 2); /* (those attached already) */
    });
}

int ica_cameras(void) {
    ica_start();
    @synchronized(g_nodes) {
        return (int)g_cams.count;
    }
}

/* (its catalog: 15 s at most) */
static void wait_ready(ICANode *n) {
    int i;
    dispatch_semaphore_t s = dispatch_semaphore_create(0);
    while (n.parent) n = n.parent;
    for (i = 0; i < 300 && !n.ready && !n.gone; i++) ica_wait(s, 0.05);
}

/* ---- a file's bytes and picture ---- */
static NSData *file_data(ICANode *n, long long start, long long len) {
    __block NSData *r = nil;
    if (start < 0 || start > n.size) return nil;
    if (len < 0 || len > n.size - start) len = n.size - start;
    if (n.path) {
        NSData *d = [NSData dataWithContentsOfFile:n.path options:NSDataReadingMappedIfSafe error:nil];
        return (long long)d.length >= start + len ? [d subdataWithRange:NSMakeRange((NSUInteger)start, (NSUInteger)len)]
                                                  : nil;
    }
    dispatch_semaphore_t s = dispatch_semaphore_create(0);
    [(ICCameraFile *)n.item requestReadDataAtOffset:(off_t)start
                                             length:(off_t)len
                                         completion:^(NSData *d, NSError *e) {
                                           r = d;
                                           ILOG("[ica] read %s: %lu bytes %s\n", n.name.UTF8String,
                                               (unsigned long)d.length, e ? e.localizedDescription.UTF8String : "");
                                           dispatch_semaphore_signal(s);
                                         }];
    ica_wait(s, 120);
    return r;
}

/* The thumbnail picture of n, a file of a camera or of a folder; NULL if it has none. */
static CGImageRef thumb(ICANode *n) CF_RETURNS_RETAINED;

static CGImageRef thumb(ICANode *n) {
    CGImageSourceRef s = NULL;
    CGImageRef im = NULL;
    __block NSData *t = nil;
    if (n.path)
        s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:n.path], NULL);
    else {
        dispatch_semaphore_t w = dispatch_semaphore_create(0);
        [(ICCameraFile *)n.item requestThumbnailDataWithOptions:@{}
            completion:^(NSData *d, NSError *e) {
              t = d;
              dispatch_semaphore_signal(w);
            }];
        ica_wait(w, 20);
        if (t) s = CGImageSourceCreateWithData((__bridge CFDataRef)t, NULL);
    }
    if (s) {
        im = CGImageSourceCreateThumbnailAtIndex(
            s, 0, (__bridge CFDictionaryRef) @{
                (id)kCGImageSourceCreateThumbnailFromImageIfAbsent : @YES,
                (id)kCGImageSourceThumbnailMaxPixelSize : @160,
                (id)kCGImageSourceCreateThumbnailWithTransform : @YES
            });
        CFRelease(s);
    }
    return im;
}

static NSData *thumb_data(ICANode *n, u32 fmt) {
    CGImageRef im = thumb(n);
    NSMutableData *d = [NSMutableData new];
    CGImageDestinationRef o;
    CFStringRef ty = fmt == fourcc("tiff")   ? CFSTR("public.tiff")
                     : fmt == fourcc("png ") ? CFSTR("public.png")
                                             : CFSTR("public.jpeg");
    if (!im) return nil;
    if ((o = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)d, ty, 1, NULL))) {
        CGImageDestinationAddImage(o, im, NULL);
        CGImageDestinationFinalize(o);
        CFRelease(o);
    }
    CGImageRelease(im);
    return d.length ? d : nil;
}

static NSData *thumb_rgb(ICANode *n) { /* ICAThumbnail: width, height, size, RGB */
    CGImageRef im = thumb(n);
    size_t w, h, k;
    u8 *b;
    CGColorSpaceRef cs;
    CGContextRef x;
    NSMutableData *d;
    u32 hd[3];
    if (!im) return nil;
    w = CGImageGetWidth(im);
    h = CGImageGetHeight(im);
    b = calloc(w * h, 4);
    cs = CGColorSpaceCreateDeviceRGB();
    if ((x = CGBitmapContextCreate(b, w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipLast))) {
        CGContextDrawImage(x, CGRectMake(0, 0, w, h), im);
        CGContextRelease(x);
    }
    CGColorSpaceRelease(cs);
    CGImageRelease(im);
    hd[0] = __builtin_bswap32((u32)w);
    hd[1] = __builtin_bswap32((u32)h);
    hd[2] = __builtin_bswap32((u32)(w * h * 3));
    d = [NSMutableData dataWithBytes:hd length:12];
    for (k = 0; k < w * h; k++) {
        b[3 * k] = b[4 * k];
        b[3 * k + 1] = b[4 * k + 1];
        b[3 * k + 2] = b[4 * k + 2];
    }
    [d appendBytes:b length:w * h * 3];
    free(b);
    return d;
}

static BOOL delete_node(ICANode *n) {
    if (n.path) {
        if (![NSFileManager.defaultManager removeItemAtPath:n.path error:nil]) return NO;
    } else {
        ICANode *r = n;
        while (r.parent) r = r.parent;
        if (!n.item) return NO;
        [r.cam requestDeleteFiles:@[ n.item ]];
    }
    @synchronized(g_nodes) {
        [n.parent.kids removeObject:n];
        n.gone = YES;
    }
    return YES;
}

/* ---- dictionaries: today's names and 10.4's four letter ones ---- */
static NSString *date_str(NSDate *d, NSString *f) {
    NSDateFormatter *x = [NSDateFormatter new];
    x.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    x.dateFormat = f;
    return [x stringFromDate:d];
}

/* The property dictionary of a device, folder or file, as Image Capture's ICACopyObjectPropertyDictionary gives it.
   deep: with those inside. */
static NSMutableDictionary *node_dict(ICANode *n, int deep) {
    NSMutableDictionary *d = [NSMutableDictionary new];
    NSNumber *o = @((int)OBJ(n.idx));
    d[@"objectID"] = o;
    d[@"icao"] = o;
    d[@"name"] = n.name;
    d[@"ifil"] = n.name;
    if (n.kind == N_FILE) {
        d[@"dataSize"] = @(n.size);
        d[@"isiz"] = @(n.size);
        d[@"file"] = @((int)node_sub(n));
        if (n.w) {
            d[@"width"] = @(n.w);
            d[@"height"] = @(n.h);
        }
        if (n.date) {
            NSString *s = date_str(n.date, @"yyyy:MM:dd HH:mm:ss");
            d[@"creationDate"] = s;
            d[@"modificationDate"] = s;
            d[@"9003"] = date_str(n.date, @"yyyyMMdd'T'HHmmss.0");
        }
    } else if (n.kind == N_CAMERA) {
        d[@"deviceType"] = @"camera";
        d[@"transportType"] = n.cam && ![n.cam.transportType isEqual:@"ICTransportTypeUSB"] ? @"MassStorage" : @"USB";
        d[@"remote"] = @NO;
        if (n.cam.usbVendorID) {
            d[@"vendorID"] = @(n.cam.usbVendorID);
            d[@"productID"] = @(n.cam.usbProductID);
            d[@"usbLocationID"] = @(n.cam.usbLocationID);
        }
    }
    if (deep && n.kind != N_FILE) {
        NSMutableArray *a = [NSMutableArray new];
        for (ICANode *k in n.kids) [a addObject:node_dict(k, 1)];
        d[@"tree"] = a;
    }
    return d;
}

static void flatten(ICANode *n, NSMutableArray *a) {
    for (ICANode *k in n.kids) {
        if (k.kind == N_FILE)
            [a addObject:node_dict(k, 0)];
        else
            flatten(k, a);
    }
}

/* ---- the calls. Parameter blocks are packed at 2 bytes: a header (err, refcon), then 4-byte fields and pointers ----
 */
#define AT(n4, np) (pb + O64(6, 10) + 4 * (u32)(n4) + WSZ * (u32)(np))

static void finish_call(cpu_t *c, ga_t pb, int err) {
    u32 f = c->gpr[4];
    st16(pb, (u16)(s16)err);
    if (f) guest_call(c, f, 1, &pb);
    hook_skip((u32)(s32)err);
}

#define ENTER                   \
    ga_t pb = ga_of(c->gpr[3]); \
    if (!pb || !ica_cameras()) return 0;
#define NODE(at)                               \
    ICANode *n = node_of(ld32(at));            \
    if (!n) {                                  \
        if (ld32(at) == ICA_DEVLIST) return 0; \
        finish_call(c, pb, -9905);             \
        return 1;                              \
    } /* kICAInvalidObjectErr */

static void info_out(ga_t at, ICANode *n) {
    st32(at, n ? node_type(n) : fourcc("objl"));
    st32(at + 4, n ? node_sub(n) : 0);
}

/* properties: { type, data type } for a node; a handle is node << 4 | n */
static int prop_list(ICANode *n, u32 ty[8], u32 dt[8]) {
    int k = 0;
    ty[k] = fourcc("ifil");
    dt[k++] = fourcc("TEXT");
    if (n.kind == N_FILE) {
        ty[k] = fourcc("isiz");
        dt[k++] = fourcc("ui32");
        ty[k] = fourcc("idat");
        dt[k++] = fourcc("data");
        if (is_media(n.name)) {
            ty[k] = fourcc("thum");
            dt[k++] = fourcc("thum");
        }
        if (n.date) {
            ty[k] = fourcc("9003");
            dt[k++] = fourcc("TEXT");
        }
        if (n.w) {
            ty[k] = fourcc("0100");
            dt[k++] = fourcc("ui32");
            ty[k] = fourcc("0101");
            dt[k++] = fourcc("ui32");
        }
    }
    return k;
}

#define PROP(n, k) (0x50000000u | (u32)(n).idx << 4 | (u32)(k))

static ICANode *prop_node(u32 p, int *k) {
    ICANode *n = (p >> 28) == 5 ? node_of(OBJ(p >> 4 & 0xffffff)) : nil;
    u32 t[8], d[8];
    *k = (int)(p & 15);
    return n && *k < prop_list(n, t, d) ? n : nil;
}

static NSData *prop_data(ICANode *n, u32 ty, long long start, long long len) {
    NSData *d = nil;
    u32 v = 0;
    if (ty == fourcc("idat")) return file_data(n, start, len);
    if (ty == fourcc("thum"))
        d = n.data ?: (n.data = thumb_rgb(n));
    else if (ty == fourcc("ifil") || ty == fourcc("9003")) {
        const char *s = ty == fourcc("ifil") ? n.name.UTF8String : date_str(n.date, @"yyyyMMdd'T'HHmmss.0").UTF8String;
        d = [NSData dataWithBytes:s length:strlen(s) + 1];
    } else {
        v = __builtin_bswap32(ty == fourcc("isiz") ? (u32)n.size : ty == fourcc("0100") ? (u32)n.w : (u32)n.h);
        d = [NSData dataWithBytes:&v length:4];
    }
    if (!d || start < 0 || start > (long long)d.length) return nil;
    if (len < 0 || len > (long long)d.length - start) len = (long long)d.length - start;
    return [d subdataWithRange:NSMakeRange((NSUInteger)start, (NSUInteger)len)];
}

static void pinfo_out(ga_t at, ICANode *n, int k) {
    u32 t[8], d[8], sz;
    prop_list(n, t, d);
    sz = t[k] == fourcc("idat") ? (u32)n.size : (u32)prop_data(n, t[k], 0, -1).length;
    st32(at, t[k]);
    st32(at + 4, d[k]);
    st32(at + 8, sz);
    st32(at + 12, 2 /* kICAFlagReadAccess */);
}

/* object, CFDictionaryRef * (or 0: left in the block for the completion) */
static int ica_copydict(cpu_t *c) {
    ENTER ga_t out = ldp(AT(1, 0));
    u32 o = ld32(AT(0, 0)), tmp = 0, mk = guest_scratch_mark();
    NSMutableDictionary *d;
    if (o == ICA_DEVLIST) {
        NSMutableArray *a = [NSMutableArray new];
        @synchronized(g_nodes) {
            for (ICANode *n in g_cams) [a addObject:node_dict(n, 0)];
        }
        d = [NSMutableDictionary dictionaryWithObject:a forKey:@"devices"];
    } else {
        NODE(AT(0, 0)) wait_ready(n);
        @synchronized(g_nodes) {
            d = node_dict(n, 1);
            if (n.kind != N_FILE) {
                NSMutableArray *a = [NSMutableArray new];
                flatten(n, a);
                d[@"data"] = a;
            }
        }
    }
    if (!out && c->gpr[4]) {
        if (!(tmp = guest_scratch(WSZ))) return 0;
        stp(tmp, 0);
        stp(AT(1, 0), out = tmp);
    }
    if (out) stp(out, guest_cf_from_native(c, (__bridge CFTypeRef)d));
    finish_call(c, pb, out ? 0 : -50);
    if (tmp) {
        stp(AT(1, 0), 0);
        guest_scratch_release(mk);
    }
    return 1;
}

static NSArray<ICANode *> *kids_of(u32 o, ICANode *n) {
    NSArray *a;
    if (n) wait_ready(n);
    @synchronized(g_nodes) {
        a = [(o == ICA_DEVLIST ? g_cams : n.kids) copy];
    }
    return a;
}

static int ica_childcount(cpu_t *c) {
    ENTER u32 o = ld32(AT(0, 0));
    ICANode *n = node_of(o);
    if (o != ICA_DEVLIST && !n) {
        finish_call(c, pb, -9905);
        return 1;
    }
    st32(AT(1, 0), (u32)kids_of(o, n).count);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_nthchild(cpu_t *c) { /* parent, index, child, info */
    ENTER u32 o = ld32(AT(0, 0)), i = ld32(AT(1, 0));
    ICANode *n = node_of(o);
    NSArray<ICANode *> *a;
    if (o != ICA_DEVLIST && !n) {
        finish_call(c, pb, -9905);
        return 1;
    }
    a = kids_of(o, n);
    if (i >= a.count) {
        finish_call(c, pb, -9907);
        return 1;
    }
    st32(AT(2, 0), OBJ(a[i].idx));
    info_out(AT(3, 0), a[i]);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_objinfo(cpu_t *c) {
    ENTER if (ld32(AT(0, 0)) == ICA_DEVLIST) {
        info_out(AT(1, 0), nil);
        finish_call(c, pb, 0);
        return 1;
    }
    NODE(AT(0, 0)) info_out(AT(1, 0), n);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_parent(cpu_t *c) {
    ENTER NODE(AT(0, 0)) st32(AT(1, 0), n.parent ? OBJ(n.parent.idx) : ICA_DEVLIST);
    info_out(AT(2, 0), n.parent);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_root(cpu_t *c) {
    ENTER NODE(AT(0, 0)) st32(AT(1, 0), ICA_DEVLIST);
    info_out(AT(2, 0), nil);
    (void)n;
    finish_call(c, pb, 0);
    return 1;
}

static int ica_getrefcon(cpu_t *c) {
    ENTER NODE(AT(0, 0)) st32(AT(1, 0), n.refcon);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_setrefcon(cpu_t *c) {
    ENTER NODE(AT(0, 0)) n.refcon = ld32(AT(1, 0));
    finish_call(c, pb, 0);
    return 1;
}

static int ica_propcount(cpu_t *c) {
    ENTER u32 t[8], d[8];
    NODE(AT(0, 0)) st32(AT(1, 0), (u32)prop_list(n, t, d));
    finish_call(c, pb, 0);
    return 1;
}

static int ica_nthprop(cpu_t *c) {
    ENTER u32 t[8], d[8], i = ld32(AT(1, 0));
    NODE(AT(0, 0)) if (i >= (u32)prop_list(n, t, d)) {
        finish_call(c, pb, -9907);
        return 1;
    }
    st32(AT(2, 0), PROP(n, i));
    pinfo_out(AT(3, 0), n, (int)i);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_propbytype(cpu_t *c) { /* object, type, property, info */
    ENTER u32 t[8], d[8], want = ld32(AT(1, 0));
    int k, m;
    NODE(AT(0, 0))
    for (k = 0, m = prop_list(n, t, d); k < m && t[k] != want; k++);
    /* kICAPropertyTypeNotFoundErr */
    if (k == m) {
        finish_call(c, pb, -9908);
        return 1;
    }
    st32(AT(2, 0), PROP(n, k));
    pinfo_out(AT(3, 0), n, k);
    finish_call(c, pb, 0);
    return 1;
}

#define PNODE                                   \
    int k;                                      \
    ICANode *n = prop_node(ld32(AT(0, 0)), &k); \
    if (!n) {                                   \
        finish_call(c, pb, -9906);              \
        return 1;                               \
    }

static int ica_propinfo(cpu_t *c) {
    ENTER PNODE pinfo_out(AT(1, 0), n, k);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_propdata(cpu_t *c) { /* property, start, size, data *, actual, type */
    ENTER PNODE u32 t[8], d[8];
    ga_t p = ldp(AT(3, 0));
    s32 len = (s32)ld32(AT(2, 0));
    NSData *x;
    prop_list(n, t, d);
    x = prop_data(n, t[k], ld32(AT(1, 0)), len);
    if (!x || !p) {
        finish_call(c, pb, x ? -50 : -9900);
        return 1;
    }
    mem_copyout(p, x.bytes, x.length);
    st32(AT(3, 1), (u32)x.length);
    st32(AT(4, 1), d[k]);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_propparent(cpu_t *c) {
    ENTER PNODE st32(AT(1, 0), OBJ(n.idx));
    info_out(AT(2, 0), n);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_thumb(cpu_t *c) { /* object, format, CFDataRef * */
    ENTER NODE(AT(0, 0)) NSData *d = n.kind == N_FILE ? thumb_data(n, ld32(AT(1, 0))) : nil;
    ga_t out = ldp(AT(2, 0));
    if (out) stp(out, d ? guest_cf_from_native(c, (__bridge CFTypeRef)d) : 0);
    finish_call(c, pb, d && out ? 0 : -9908);
    return 1;
}

static int ica_data(cpu_t *c) { /* object, size_t start, size_t size, CFDataRef * */
    ENTER NODE(AT(0, 0)) NSData *d = n.kind == N_FILE
                                         ? file_data(n, (long long)ldp(AT(1, 0)),
                                               WSZ == 4 && ldp(AT(1, 1)) == 0xffffffffu ? -1 : (long long)ldp(AT(1, 1)))
                                         : nil;
    ga_t out = ldp(AT(1, 2));
    if (out) stp(out, d ? guest_cf_from_native(c, (__bridge CFTypeRef)d) : 0);
    finish_call(c, pb, d && out ? 0 : -9900);
    return 1;
}

/* object, FSRef *folder, flags, type, creator, rotation, FSRef *file */
static int ica_download(cpu_t *c) {
    static u32 mkpath, mkref;
    ENTER NODE(AT(0, 0)) ga_t a[4];
    u32 mk, buf, fl = ld32(AT(1, 1));
    ga_t out = ldp(AT(5, 1));
    char dir[1024];
    NSString *to, *base;
    int k, ok;
    NSFileManager *fm = NSFileManager.defaultManager;
    if (n.kind != N_FILE) {
        finish_call(c, pb, -9905);
        return 1;
    }
    if (!mkpath) {
        mkpath = guest_sym("CarbonCore", "_FSRefMakePath");
        mkref = guest_sym("CarbonCore", "_FSPathMakeRef");
    }
    if (!mkpath || !mkref) return 0;
    mk = guest_scratch_mark();
    buf = guest_scratch(1024);
    a[0] = ldp(AT(1, 0));
    a[1] = buf;
    a[2] = 1024;
    if (!a[0] || (s16)guest_call(c, mkpath, 3, a)) {
        guest_scratch_release(mk);
        finish_call(c, pb, -43);
        return 1;
    }
    mem_copyin(dir, buf, sizeof dir);
    dir[1023] = 0;
    base = n.name;
    to = [@(dir) stringByAppendingPathComponent:base];
    for (k = 1; [fm fileExistsAtPath:to] && k < 10000; k++) /* (a name already taken: the next free one) */
        to = [@(dir) stringByAppendingPathComponent:[[base.stringByDeletingPathExtension stringByAppendingFormat:@" %d",
                                                        k] stringByAppendingPathExtension:base.pathExtension]];
    ok = n.path ? [fm copyItemAtPath:n.path toPath:to error:nil] : 0;
    if (!n.path) { /* in pieces: a movie can be larger than memory */
        NSFileHandle *h =
            [fm createFileAtPath:to contents:nil attributes:nil] ? [NSFileHandle fileHandleForWritingAtPath:to] : nil;
        long long at = 0;
        ok = h != nil;
        while (ok && at < n.size) @autoreleasepool {
                NSData *d = file_data(n, at, 4 << 20);
                if (!d.length || ![h writeData:d error:nil]) ok = 0;
                at += (long long)d.length;
            }
        [h closeFile];
        if (!ok) [fm removeItemAtPath:to error:nil];
    }
    ILOG("[ica] download %s to %s: %d\n", n.name.UTF8String, to.UTF8String, ok);
    if (ok && n.date)
        [fm setAttributes:@{NSFileModificationDate : n.date, NSFileCreationDate : n.date} ofItemAtPath:to error:nil];
    if (ok && (fl & 0x10) && ld32(AT(2, 1)))
        [fm setAttributes:@{
            NSFileHFSTypeCode : @(ld32(AT(2, 1))),
            NSFileHFSCreatorCode : @(ld32(AT(3, 1)))
        }
             ofItemAtPath:to
                    error:nil];
    if (ok && out) {
        const char *s = to.fileSystemRepresentation;
        if (strlen(s) < 1024) {
            mem_copyout(buf, s, strlen(s) + 1);
            a[0] = buf;
            a[1] = out;
            a[2] = 0;
            guest_call(c, mkref, 3, a);
        }
    }
    guest_scratch_release(mk);
    if (ok && (fl & 1)) delete_node(n);
    finish_call(c, pb, ok ? 0 : -9900);
    return 1;
}

/* object, message { type, start, data *, size, data type }, result */
static int ica_message(cpu_t *c) {
    ENTER u32 m = ld32(AT(1, 0)), r = 0;
    int e = 0;
    if (ld32(AT(0, 0)) == ICA_DEVLIST) return 0;
    NODE(AT(0, 0))
    /* kICAMessageCameraDeleteOne */
    if (m == fourcc("dele") || m == fourcc("del1")) e = n.kind == N_FILE && delete_node(n) ? 0 : -9900;
    /* (taking pictures: not offered) */
    else if (m != fourcc("open") && m != fourcc("clos") && m != fourcc("chkd") && m != fourcc("rese") &&
             m != fourcc("sync") && m != fourcc("rclk"))
        e = -9900;
    if (m == fourcc("rclk")) r = (u32)(time(NULL) + 2082844800);
    st32(AT(4, 1), r);
    finish_call(c, pb, e);
    return 1;
}

static int ica_open(cpu_t *c) {
    ENTER NODE(AT(0, 0)) st32(AT(1, 0), (u32)n.idx);
    finish_call(c, pb, 0);
    return 1;
}

static int ica_close(cpu_t *c) {
    ENTER finish_call(c, pb, 0);
    return 1;
}

/* events */
static void ica_callout(cpu_t *c) {
    static u32 mkproc;
    int i, k, e;

    struct {
        u32 type, obj;
    } q[64];

    (void)mkproc;
    @synchronized(g_nodes) {
        k = g_nevents;
        memcpy(q, g_iev, sizeof q);
        g_nevents = 0;
    }
    for (e = 0; e < k; e++)
        for (i = 0; i < 32; i++)
            if (g_ireg[i].proc) {
                if (g_ireg[i].arr) { /* (type, dictionary) */
                    CFStringRef ty = q[e].type == fourcc("edea") ? CFSTR("ICANotificationTypeDeviceAdded")
                                                                 : CFSTR("ICANotificationTypeDeviceRemoved");
                    NSDictionary *d = @{
                        @"ICANotificationTypeKey" : (__bridge NSString *)ty,
                        @"ICANotificationICAObjectKey" : @((int)q[e].obj),
                        @"ICANotificationDeviceICAObjectKey" : @((int)q[e].obj),
                        @"ICANotificationDeviceListICAObjectKey" : @((int)ICA_DEVLIST),
                        @"ICANotificationClassKey" : @"ICANotificationClassPTPStandard"
                    };
                    ga_t a[2] = {guest_cf_from_native(c, ty), guest_cf_from_native(c, (__bridge CFTypeRef)d)};
                    guest_call(c, g_ireg[i].proc, 2, a);
                    guest_cf_release(c, a[0]);
                    guest_cf_release(c, a[1]);
                } else if (!g_ireg[i].type || g_ireg[i].type == q[e].type) { /* the parameter block, filled in */
                    ga_t pb = g_ireg[i].pb;
                    if (!mem_mapped(pb, 24)) continue;
                    st16(pb, 0);
                    st32(AT(0, 0), q[e].obj);
                    st32(AT(1, 0), q[e].type);
                    guest_call(c, g_ireg[i].proc, 1, &pb);
                }
            }
}

static int ica_register(cpu_t *c, int arr) { /* object, type (or a CFArray), procedure */
    ga_t pb = ga_of(c->gpr[3]);
    u32 proc, obj;
    ga_t a[5];
    u32 mk, x;
    ga_t mp, src, rl, mode;
    int i;
    mach_port_t p = 0;
    if (!pb || getenv("PPCX_NO_CAMERAS")) return 0;
    ica_start();
    obj = ld32(AT(0, 0));
    proc = arr ? ldp(AT(1, 1)) : ldp(AT(2, 0));
    /* (0: no longer) */
    for (i = 0; i < 32; i++)
        if (g_ireg[i].proc && g_ireg[i].obj == obj && g_ireg[i].arr == (u32)arr &&
            (arr || g_ireg[i].type == ld32(AT(1, 0))))
            g_ireg[i].proc = 0;
    if (proc)
        for (i = 0; i < 32; i++)
            if (!g_ireg[i].proc) {
                g_ireg[i].pb = pb;
                g_ireg[i].arr = (u32)arr;
                g_ireg[i].obj = obj;
                g_ireg[i].type = arr ? 0 : ld32(AT(1, 0));
                g_ireg[i].proc = proc;
                break;
            }
    if (proc && !g_iport && !mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p)) {
        u32 cm = guest_sym("CoreFoundation", "_kCFRunLoopCommonModes");
        mk = guest_scratch_mark();
        x = guest_scratch(5 * WSZ);
        a[0] = 0;
        a[1] = p;
        a[2] = guest_hostfn(ica_callout);
        a[3] = x;
        a[4] = 0;
        mp = guest_call(c, guest_sym("CoreFoundation", "_CFMachPortCreateWithPort"), 5, a);
        guest_scratch_release(mk);
        a[0] = 0;
        a[1] = mp;
        a[2] = 0;
        src = mp ? guest_call(c, guest_sym("CoreFoundation", "_CFMachPortCreateRunLoopSource"), 3, a) : 0;
        rl = guest_call(c, guest_sym("CoreFoundation", "_CFRunLoopGetMain"), 0, a);
        mode = cm ? ldp(cm) : 0;
        if (src && rl && mode) {
            a[0] = rl;
            a[1] = src;
            a[2] = mode;
            guest_call(c, guest_sym("CoreFoundation", "_CFRunLoopAddSource"), 3, a);
            g_iport = p;
        }
    }
    finish_call(c, pb, 0);
    return 1;
}

/* by number, from svc.c's hooks: 1 when answered (0: no camera, or the device list with none) */
int ica_call(cpu_t *c, int f) {
    static int (*t[])(cpu_t *) = {ica_copydict, ica_childcount, ica_nthchild, ica_objinfo, ica_parent, ica_root,
        ica_getrefcon, ica_setrefcon, ica_propcount, ica_nthprop, ica_propbytype, ica_propinfo, ica_propdata,
        ica_propparent, ica_thumb, ica_data, ica_download, ica_message, ica_open, ica_close};
    @autoreleasepool {
        if (f == 100 || f == 101) return ica_register(c, f == 101);
        return t[f](c);
    }
}
