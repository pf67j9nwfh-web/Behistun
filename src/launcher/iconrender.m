// iconrender.m - render an Icon Composer document (X.icon: icon.json + Assets/*.svg) into a classic
// macOS .iconset (PNG sizes for iconutil), for systems and build machines without actool / Icon
// Composer. Draws the macOS icon shape (824 of 1024, continuous corners) filled with the document's
// fill, then its layers back to front (the first layer in icon.json is the frontmost), each SVG at its
// position and scale (points on the 1024 canvas, y down), with the group's neutral shadow and a light
// glass edge. Liquid Glass's live effects are not reproduced.
// usage: iconrender X.icon OUT.iconset
#import <Cocoa/Cocoa.h>

static NSColor *colorFrom(NSString *s) {  // "display-p3:r,g,b,a" / "srgb:..." / "extended-gray:..."
    NSArray *p = [s componentsSeparatedByString:@":"];
    NSArray *v = [p.lastObject componentsSeparatedByString:@","];
    CGFloat c[4] = {0, 0, 0, 1};
    for (NSUInteger i = 0; i < v.count && i < 4; i++) c[i] = [v[i] doubleValue];
    if (v.count == 2) return [NSColor colorWithWhite:c[0] alpha:c[1]];
    if ([p[0] hasPrefix:@"display-p3"]) return [NSColor colorWithDisplayP3Red:c[0] green:c[1] blue:c[2] alpha:c[3]];
    return [NSColor colorWithSRGBRed:c[0] green:c[1] blue:c[2] alpha:c[3]];
}

static NSBezierPath *squircle(NSRect r) {  // macOS app icon shape (continuous-corner approximation)
    CGFloat w = r.size.width, rad = w * 0.2237;
    NSBezierPath *p = [NSBezierPath bezierPath];
    // smoother than a circle arc
    CGFloat x0 = NSMinX(r), y0 = NSMinY(r), x1 = NSMaxX(r), y1 = NSMaxY(r), k = rad * 1.28;
    [p moveToPoint:NSMakePoint(x0 + k, y0)];
    [p lineToPoint:NSMakePoint(x1 - k, y0)];
    [p curveToPoint:NSMakePoint(x1, y0 + k)
        controlPoint1:NSMakePoint(x1 - k * 0.35, y0)
        controlPoint2:NSMakePoint(x1, y0 + k * 0.35)];
    [p lineToPoint:NSMakePoint(x1, y1 - k)];
    [p curveToPoint:NSMakePoint(x1 - k, y1)
        controlPoint1:NSMakePoint(x1, y1 - k * 0.35)
        controlPoint2:NSMakePoint(x1 - k * 0.35, y1)];
    [p lineToPoint:NSMakePoint(x0 + k, y1)];
    [p curveToPoint:NSMakePoint(x0, y1 - k)
        controlPoint1:NSMakePoint(x0 + k * 0.35, y1)
        controlPoint2:NSMakePoint(x0, y1 - k * 0.35)];
    [p lineToPoint:NSMakePoint(x0, y0 + k)];
    [p curveToPoint:NSMakePoint(x0 + k, y0)
        controlPoint1:NSMakePoint(x0, y0 + k * 0.35)
        controlPoint2:NSMakePoint(x0 + k * 0.35, y0)];
    [p closePath];
    return p;
}

// Draws the icon document at px x px: shadow, rounded square with its fill, the layers, and a light edge.
static NSBitmapImageRep *renderIconDocument(NSString *doc, NSDictionary *j, int px) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                    pixelsWide:px
                                                                    pixelsHigh:px
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSCalibratedRGBColorSpace
                                                                   bytesPerRow:0
                                                                  bitsPerPixel:0];
    rep = [rep bitmapImageRepByRetaggingWithColorSpace:[NSColorSpace displayP3ColorSpace]];
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext setCurrentContext:g];
    g.imageInterpolation = NSImageInterpolationHigh;
    CGFloat s = px / 1024.0;
    NSAffineTransform *t = [NSAffineTransform transform];
    [t scaleBy:s];
    [t concat];
    NSRect shape = NSMakeRect(100, 100, 824, 824);  // the icon grid: 824 pt shape on the 1024 canvas
    CGFloat u = 824.0 / 1024.0;  // document points -> icon points

    // drop shadow of the whole icon
    [NSGraphicsContext saveGraphicsState];
    NSShadow *sh = [NSShadow new];
    sh.shadowColor = [NSColor colorWithWhite:0 alpha:0.35];
    sh.shadowBlurRadius = 18;
    sh.shadowOffset = NSMakeSize(0, -10);
    [sh set];
    [[NSColor blackColor] set];
    [squircle(shape) fill];
    [NSGraphicsContext restoreGraphicsState];

    // fill
    NSBezierPath *clip = squircle(shape);
    [NSGraphicsContext saveGraphicsState];
    [clip addClip];
    NSDictionary *fill = j[@"fill"];
    NSArray *lg = fill[@"linear-gradient"];
    if ([lg isKindOfClass:[NSArray class]] && lg.count >= 2) {
        NSGradient *gr = [[NSGradient alloc] initWithStartingColor:colorFrom(lg[0]) endingColor:colorFrom(lg[1])];
        [gr drawInRect:shape angle:-90];  // first colour at the top
    } else if ([fill[@"solid"] isKindOfClass:[NSString class]]) {
        [colorFrom(fill[@"solid"]) set];
        NSRectFill(shape);
    } else {
        [[NSColor whiteColor] set];
        NSRectFill(shape);
    }

    // layers, back to front, group by group (the last group is the backmost)
    NSArray *groups = j[@"groups"];
    for (NSInteger gi = (NSInteger)groups.count - 1; gi >= 0; gi--) {
        NSDictionary *grp = groups[gi];
        NSArray *layers = grp[@"layers"];
        if (!layers.count) continue;
        CGFloat shOp = [grp[@"shadow"][@"opacity"] respondsToSelector:@selector(doubleValue)]
                           ? [grp[@"shadow"][@"opacity"] doubleValue]
                           : 0.5;
        BOOL transl = [grp[@"translucency"][@"enabled"] boolValue];
        CGFloat tv = transl ? [grp[@"translucency"][@"value"] doubleValue] : 0;
        for (NSInteger li = (NSInteger)layers.count - 1; li >= 0; li--) {
            NSDictionary *L = layers[li];
            if ([L[@"hidden"] boolValue]) continue;
            NSString *f =
                [[doc stringByAppendingPathComponent:@"Assets"] stringByAppendingPathComponent:L[@"image-name"]];
            NSImage *im = [[NSImage alloc] initWithContentsOfFile:f];
            if (!im) {
                fprintf(stderr, "iconrender: cannot read %s\n", f.UTF8String);
                continue;
            }
            // the image's own size in points: its viewBox (SVG) or its size
            NSSize nat = im.size;
            NSString *svg = [NSString stringWithContentsOfFile:f encoding:NSUTF8StringEncoding error:nil];
            NSRange vb = [svg rangeOfString:@"viewBox=\""];
            if (vb.location != NSNotFound) {
                NSString *rest = [svg substringFromIndex:NSMaxRange(vb)];
                NSArray *n = [[rest substringToIndex:[rest rangeOfString:@"\""].location]
                    componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@" ,"]];
                if (n.count == 4) nat = NSMakeSize([n[2] doubleValue], [n[3] doubleValue]);
            }
            NSDictionary *pos = L[@"position"];
            CGFloat sc = pos[@"scale"] ? [pos[@"scale"] doubleValue] : 1.0;
            NSArray *tr = pos[@"translation-in-points"];
            CGFloat tx = tr.count == 2 ? [tr[0] doubleValue] : 0, ty = tr.count == 2 ? [tr[1] doubleValue] : 0;
            CGFloat w = nat.width * sc * u, h = nat.height * sc * u;
            NSRect r = NSMakeRect(512 + tx * u - w / 2, 512 - ty * u - h / 2, w, h);
            CGFloat op = (L[@"opacity"] ? [L[@"opacity"] doubleValue] : 1.0) * (1.0 - tv * 0.25);
            [NSGraphicsContext saveGraphicsState];
            NSShadow *ls = [NSShadow new];
            ls.shadowColor = [NSColor colorWithWhite:0 alpha:0.30 * shOp * 2];
            ls.shadowBlurRadius = 14;
            ls.shadowOffset = NSMakeSize(0, -8);
            [ls set];
            [im drawInRect:r
                      fromRect:NSZeroRect
                     operation:NSCompositingOperationSourceOver
                      fraction:op
                respectFlipped:YES
                         hints:nil];
            [NSGraphicsContext restoreGraphicsState];
        }
    }
    // glass: a soft highlight at the top and a thin light edge
    NSGradient *hl = [[NSGradient alloc] initWithColorsAndLocations:[NSColor colorWithWhite:1 alpha:0.18], 0.0,
        [NSColor colorWithWhite:1 alpha:0.0], 0.45, nil];
    [hl drawInRect:shape angle:-90];
    [NSGraphicsContext restoreGraphicsState];
    NSBezierPath *edge = squircle(NSInsetRect(shape, 1.5, 1.5));
    edge.lineWidth = 3;
    [[NSColor colorWithWhite:1 alpha:0.22] set];
    [edge stroke];
    [NSGraphicsContext restoreGraphicsState];
    return rep;
}

// Writes the ten sizes of an iconset.
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 3) {
            fprintf(stderr, "usage: iconrender X.icon OUT.iconset\n");
            return 2;
        }
        NSString *doc = @(argv[1]), *out = @(argv[2]);
        NSDictionary *j = [NSJSONSerialization
            JSONObjectWithData:[NSData dataWithContentsOfFile:[doc stringByAppendingPathComponent:@"icon.json"]]
                       options:0
                         error:nil];
        if (!j) {
            fprintf(stderr, "iconrender: no icon.json in %s\n", argv[1]);
            return 1;
        }
        [[NSFileManager defaultManager] createDirectoryAtPath:out
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        int sizes[] = {16, 32, 128, 256, 512};
        for (int i = 0; i < 5; i++)
            for (int sc = 1; sc <= 2; sc++) {
                int px = sizes[i] * sc;
                NSString *name = sc == 1 ? [NSString stringWithFormat:@"icon_%dx%d.png", sizes[i], sizes[i]]
                                         : [NSString stringWithFormat:@"icon_%dx%d@2x.png", sizes[i], sizes[i]];
                NSData *png = [renderIconDocument(doc, j, px) representationUsingType:NSBitmapImageFileTypePNG
                                                                           properties:@{}];
                if (![png writeToFile:[out stringByAppendingPathComponent:name] atomically:YES]) return 1;
            }
    }
    return 0;
}
