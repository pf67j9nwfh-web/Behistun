/* caq: Core Animation drawn into a bitmap - a layer tree (background colors, a border, corner radius, opacity, a
   sublayer transform, a text layer, a gradient-free image layer) rendered with renderInContext:, a few pixels
   printed; CATransaction and CABasicAnimation bookkeeping (model vs presentation values, keys, durations);
   CAMediaTimingFunction control points. gcc -arch ppc -O1 -o caq caq.m -framework Cocoa -framework QuartzCore */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <stdio.h>

static CGColorRef rgb(double r, double g, double b, double a) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGFloat c[4] = {r, g, b, a};
    CGColorRef k = CGColorCreate(cs, c);
    CGColorSpaceRelease(cs);
    return k;
}

static void px(const char *what, unsigned char *buf, int w, int x, int y) {
    unsigned char *p = buf + (y * w + x) * 4; /* premultiplied RGBA, rows from the top */
    printf("%-22s (%3d,%3d) = %3d %3d %3d %3d\n", what, x, y, p[0], p[1], p[2], p[3]);
}

/* (animationKeys came with 10.6, too: 10.5 can only be asked for the one key) */
static NSArray *keys(CALayer *l) {
    return [l respondsToSelector:@selector(animationKeys)] ? [l animationKeys]
           : [l animationForKey:@"fade"]                   ? [NSArray arrayWithObject:@"fade"]
                                                           : nil;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    int w = 200, h = 160;
    unsigned char *buf = calloc((size_t)(w * h * 4), 1);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(buf, w, h, 8, w * 4, cs, kCGImageAlphaPremultipliedLast);
    CALayer *root = [CALayer layer], *a = [CALayer layer], *b = [CALayer layer], *c = [CALayer layer];
    [NSApplication sharedApplication];
    /* (setDisableActions: came with 10.6; 10.5 raises) */
    [CATransaction begin];
    [CATransaction setValue:(id)kCFBooleanTrue forKey:kCATransactionDisableActions];
    root.bounds = CGRectMake(0, 0, w, h);
    root.position = CGPointMake(w / 2.0, h / 2.0);
    root.backgroundColor = rgb(1, 1, 1, 1);
    a.frame = CGRectMake(10, 10, 80, 60);
    a.backgroundColor = rgb(1, 0, 0, 1);
    a.borderWidth = 4;
    a.borderColor = rgb(0, 0, 1, 1);
    b.frame = CGRectMake(110, 10, 80, 60);
    b.backgroundColor = rgb(0, 1, 0, 1);
    b.opacity = 0.5;
    b.cornerRadius = 20;
    c.frame = CGRectMake(60, 90, 80, 50);
    c.backgroundColor = rgb(0, 0, 0, 1);
    c.transform = CATransform3DMakeScale(0.5, 0.5, 1);
    [root addSublayer:a];
    [root addSublayer:b];
    [root addSublayer:c];
    {
        CATextLayer *t = [CATextLayer layer];
        t.frame = CGRectMake(10, 120, 40, 30);
        t.string = @"Hi";
        t.fontSize = 20;
        t.foregroundColor = rgb(0, 0, 0, 1);
        [root addSublayer:t];
        printf("text layer: string %s, font size %.0f\n", [[t string] UTF8String], t.fontSize);
    }
    [CATransaction commit];
    [root renderInContext:ctx];
    /* (the bitmap's rows run from the top: layer y up from the bottom, so y here is h - 1 - layer y) */
    px("background", buf, w, 100, h - 1 - 80);
    px("red fill", buf, w, 50, h - 1 - 40);
    px("blue border", buf, w, 11, h - 1 - 40);
    px("half green", buf, w, 150, h - 1 - 40);
    px("rounded corner", buf, w, 111, h - 1 - 11);
    px("scaled black, inside", buf, w, 100, h - 1 - 115);
    px("scaled black, outside", buf, w, 65, h - 1 - 95);
    {
        CABasicAnimation *an = [CABasicAnimation animationWithKeyPath:@"opacity"];
        an.fromValue = [NSNumber numberWithFloat:1];
        an.toValue = [NSNumber numberWithFloat:0];
        an.duration = 2;
        [a addAnimation:an forKey:@"fade"];
        printf("animation: keys %s, duration %.1f, model opacity %.1f, key path %s\n",
            [[keys(a) componentsJoinedByString:@","] UTF8String], [[a animationForKey:@"fade"] duration], a.opacity,
            [[(CABasicAnimation *)[a animationForKey:@"fade"] keyPath] UTF8String]);
        [a removeAllAnimations];
        printf("after remove: keys %lu\n", (unsigned long)[keys(a) count]);
    }
    {
        CAMediaTimingFunction *f = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
        float p1[2], p2[2];
        [f getControlPointAtIndex:1 values:p1];
        [f getControlPointAtIndex:2 values:p2];
        printf("ease in-out: (%.2f,%.2f) (%.2f,%.2f)\n", p1[0], p1[1], p2[0], p2[1]);
    }
    {
        CATransform3D t = CATransform3DRotate(CATransform3DMakeTranslation(10, 20, 0), M_PI / 2, 0, 0, 1);
        CGAffineTransform af = CATransform3DGetAffineTransform(t);
        printf("transform: affine %d, a %.2f b %.2f c %.2f d %.2f tx %.1f ty %.1f\n", CATransform3DIsAffine(t), af.a,
            af.b, af.c, af.d, af.tx, af.ty);
    }
    printf("convert: %s\n", [NSStringFromPoint(NSPointFromCGPoint([root convertPoint:CGPointMake(5, 5)
                                                                           fromLayer:a])) UTF8String]);
    printf("hit test: %s\n", [root hitTest:CGPointMake(150, 40)] == b ? "green layer" : "other");
    printf("done\n");
    [pool release];
    return 0;
}
