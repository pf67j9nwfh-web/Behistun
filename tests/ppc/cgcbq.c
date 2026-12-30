/* cgcbq: Quartz 2D calling back into the program - a CGFunction (axial and radial shadings), a coloured and
   a stencil CGPattern, a sequential and a direct-access CGDataProvider (an image), a CGDataConsumer (PNG out
   through ImageIO), a CGPath walked with CGPathApply, a CGLayer drawn twice, and a PDF context written through
   a consumer then read back. Colours are printed rounded (/16) and the callback counts as "some".
   gcc -arch ppc -O1 -o cgcbq cgcbq.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define W 64
#define H 64
static int n_func, n_pat, n_getbytes, n_rewind, n_release, n_direct, n_put, n_path;
static size_t pos;
static unsigned char img[16 * 16 * 4];

static void lerp(void *info, const CGFloat *in, CGFloat *out) {
    CGFloat t = in[0];
    n_func++;
    out[0] = t;
    out[1] = 0.25;
    out[2] = 1 - t;
    out[3] = 1;
}

static CGColorSpaceRef rgb; /* colours in Generic RGB: device RGB is the display's profile, which differs per Mac */

static void fill(CGContextRef c, CGFloat r, CGFloat g, CGFloat b) {
    CGFloat v[4] = {r, g, b, 1};
    CGContextSetFillColorSpace(c, rgb);
    CGContextSetFillColor(c, v);
}

static void pat_draw(void *info, CGContextRef c) {
    n_pat++;
    fill(c, 1, 0, 0);
    CGContextFillRect(c, CGRectMake(0, 0, 4, 4));
    fill(c, 0, 0, 1);
    CGContextFillRect(c, CGRectMake(4, 4, 4, 4));
}

static void stencil_draw(void *info, CGContextRef c) {
    n_pat++;
    CGContextFillRect(c, CGRectMake(0, 0, 4, 8));
}

static size_t seq_get(void *info, void *buf, size_t n) {
    size_t left = sizeof img - pos;
    if (n > left) n = left;
    memcpy(buf, img + pos, n);
    pos += n;
    n_getbytes++;
    return n;
}

static off_t seq_skip(void *info, off_t n) {
    pos += (size_t)n;
    return n;
}

static void seq_rewind(void *info) {
    pos = 0;
    n_rewind++;
}

static void prov_release(void *info) {
    n_release++;
}

static const void *dir_ptr(void *info) {
    n_direct++;
    return img;
}

static void dir_release_ptr(void *info, const void *p) {}

static size_t dir_get_at(void *info, void *buf, off_t at, size_t n) {
    n_direct++;
    memcpy(buf, img + at, n);
    return n;
}

static CFMutableDataRef g_out;

static size_t put(void *info, const void *buf, size_t n) {
    n_put++;
    CFDataAppendBytes(g_out, buf, n);
    return n;
}

static void cons_release(void *info) {
    n_release++;
}

static void walk(void *info, const CGPathElement *e) {
    int *k = info;
    k[e->type]++;
    n_path++;
}

static CGContextRef ctx(unsigned char **mem) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
    *mem = calloc(W * H, 4);
    CGContextRef c = CGBitmapContextCreate(*mem, W, H, 8, W * 4, cs, kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    return c;
}

static void show(const char *what, unsigned char *m, int x, int y) {
    unsigned char *p = m + ((H - 1 - y) * W + x) * 4;
    printf("%-28s (%2d,%2d) %2d %2d %2d %2d\n", what, x, y, (p[0] + 8) / 16, (p[1] + 8) / 16, (p[2] + 8) / 16,
        (p[3] + 8) / 16);
}

int main(void) {
    unsigned char *m;
    CGContextRef c;
    int i;
    rgb = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
    for (i = 0; i < 16 * 16; i++) {
        img[i * 4] = (unsigned char)(i * 16 % 256);
        img[i * 4 + 1] = (unsigned char)(i % 16 * 16);
        img[i * 4 + 2] = 0x80;
        img[i * 4 + 3] = 0xff;
    }

    /* shadings through a CGFunction */
    {
        CGFloat dom[2] = {0, 1}, rng[8] = {0, 1, 0, 1, 0, 1, 0, 1};
        CGFunctionCallbacks cb = {0, lerp, NULL};
        CGFunctionRef f = CGFunctionCreate(NULL, 1, dom, 4, rng, &cb);
        CGShadingRef ax = CGShadingCreateAxial(rgb, CGPointMake(0, 0), CGPointMake(W, 0), f, false, false);
        CGShadingRef rad = CGShadingCreateRadial(rgb, CGPointMake(32, 32), 0, CGPointMake(32, 32), 32, f, false, true);
        c = ctx(&m);
        CGContextDrawShading(c, ax);
        show("axial", m, 2, 10);
        show("axial", m, 32, 10);
        show("axial", m, 61, 10);
        printf("function called %s\n", n_func > 0 ? "some" : "never");
        CGContextRelease(c);
        free(m);
        n_func = 0;
        c = ctx(&m);
        CGContextDrawShading(c, rad);
        show("radial", m, 32, 32);
        show("radial", m, 48, 32);
        show("radial (extended)", m, 1, 1);
        printf("function called %s\n", n_func > 0 ? "some" : "never");
        CGContextRelease(c);
        free(m);
        CGShadingRelease(ax);
        CGShadingRelease(rad);
        CGFunctionRelease(f);
    }

    /* patterns */
    {
        CGPatternCallbacks pc = {0, pat_draw, NULL}, sc = {0, stencil_draw, NULL};
        CGPatternRef p = CGPatternCreate(
            NULL, CGRectMake(0, 0, 8, 8), CGAffineTransformIdentity, 8, 8, kCGPatternTilingConstantSpacing, true, &pc);
        CGColorSpaceRef pcs = CGColorSpaceCreatePattern(NULL);
        CGFloat a = 1;
        c = ctx(&m);
        CGContextSetFillColorSpace(c, pcs);
        CGContextSetFillPattern(c, p, &a);
        CGContextFillRect(c, CGRectMake(0, 0, W, H));
        show("coloured pattern", m, 1, 1);
        show("coloured pattern", m, 5, 5);
        show("coloured pattern", m, 17, 22);
        printf("pattern drawn %s\n", n_pat > 0 ? "some" : "never");
        CGContextRelease(c);
        free(m);
        CGPatternRelease(p);
        CGColorSpaceRelease(pcs);
        n_pat = 0;
        CGPatternRef s = CGPatternCreate(
            NULL, CGRectMake(0, 0, 8, 8), CGAffineTransformIdentity, 8, 8, kCGPatternTilingConstantSpacing, false, &sc);
        CGColorSpaceRef scs = CGColorSpaceCreatePattern(rgb);
        CGFloat comp[4] = {0, 1, 0, 1};
        c = ctx(&m);
        CGContextSetFillColorSpace(c, scs);
        CGContextSetFillPattern(c, s, comp);
        CGContextFillRect(c, CGRectMake(0, 0, W, H));
        show("stencil pattern", m, 1, 1);
        show("stencil pattern", m, 6, 1);
        printf("stencil drawn %s\n", n_pat > 0 ? "some" : "never");
        CGContextRelease(c);
        free(m);
        CGPatternRelease(s);
        CGColorSpaceRelease(scs);
    }

    /* images from callback providers */
    {
        CGDataProviderSequentialCallbacks sq = {0, seq_get, seq_skip, seq_rewind, prov_release};
        CGDataProviderDirectCallbacks dc = {0, dir_ptr, dir_release_ptr, dir_get_at, prov_release};
        CGDataProviderRef p1 = CGDataProviderCreateSequential(NULL, &sq),
                          p2 = CGDataProviderCreateDirect(NULL, sizeof img, &dc);
        CGImageRef i1 = CGImageCreate(
            16, 16, 8, 32, 64, rgb, kCGImageAlphaNoneSkipLast, p1, NULL, false, kCGRenderingIntentDefault);
        CGImageRef i2 = CGImageCreate(
            16, 16, 8, 32, 64, rgb, kCGImageAlphaNoneSkipLast, p2, NULL, false, kCGRenderingIntentDefault);
        c = ctx(&m);
        CGContextSetInterpolationQuality(c, kCGInterpolationNone);
        CGContextDrawImage(c, CGRectMake(0, 0, 32, 32), i1);
        CGContextDrawImage(c, CGRectMake(32, 32, 32, 32), i2);
        show("sequential image", m, 3, 3);
        show("sequential image", m, 30, 20);
        show("direct image", m, 35, 35);
        show("direct image", m, 62, 52);
        printf("sequential reads %s, direct reads %s\n", n_getbytes > 0 ? "some" : "never",
            n_direct > 0 ? "some" : "never");
        CGContextRelease(c);
        free(m);
        /* PNG out through a data consumer */
        {
            CGDataConsumerCallbacks cc = {put, cons_release};
            CGDataConsumerRef dcn;
            CGImageDestinationRef d;
            g_out = CFDataCreateMutable(NULL, 0);
            dcn = CGDataConsumerCreate(NULL, &cc);
            d = CGImageDestinationCreateWithDataConsumer(dcn, CFSTR("public.png"), 1, NULL);
            CGImageDestinationAddImage(d, i2, NULL);
            printf("PNG finalize %d, consumer writes %s, signature %s\n", CGImageDestinationFinalize(d),
                n_put > 0 ? "some" : "none",
                CFDataGetLength(g_out) > 8 && !memcmp(CFDataGetBytePtr(g_out) + 1, "PNG", 3) ? "PNG" : "other");
            CFRelease(d);
            CGDataConsumerRelease(dcn);
            CGImageSourceRef src = CGImageSourceCreateWithData(g_out, NULL);
            CGImageRef back = CGImageSourceCreateImageAtIndex(src, 0, NULL);
            printf("read back %zux%zu\n", back ? CGImageGetWidth(back) : 0, back ? CGImageGetHeight(back) : 0);
            if (back) CGImageRelease(back);
            CFRelease(src);
            CFRelease(g_out);
        }
        CGImageRelease(i1);
        CGImageRelease(i2);
        CGDataProviderRelease(p1);
        CGDataProviderRelease(p2);
        printf("provider/consumer releases %d\n", n_release);
    }

    /* a path walked */
    {
        CGMutablePathRef p = CGPathCreateMutable();
        int k[5] = {0};
        CGPathAddEllipseInRect(p, NULL, CGRectMake(0, 0, 20, 10));
        CGPathAddRect(p, NULL, CGRectMake(1, 2, 3, 4));
        CGPathMoveToPoint(p, NULL, 5, 5);
        CGPathAddQuadCurveToPoint(p, NULL, 6, 7, 8, 9);
        CGPathCloseSubpath(p);
        CGPathApply(p, k, walk);
        CGRect b = CGPathGetBoundingBox(p);
        printf("path elements move %d line %d quad %d curve %d close %d, bounds %.1f %.1f %.1f %.1f, contains %d %d\n",
            k[0], k[1], k[2], k[3], k[4], b.origin.x, b.origin.y, b.size.width, b.size.height,
            CGPathContainsPoint(p, NULL, CGPointMake(10, 5), false),
            CGPathContainsPoint(p, NULL, CGPointMake(19.9, 9.9), false));
        CGPathRelease(p);
    }

    /* a layer drawn twice */
    {
        CGLayerRef l;
        CGContextRef lc;
        c = ctx(&m);
        l = CGLayerCreateWithContext(c, CGSizeMake(16, 16), NULL);
        lc = CGLayerGetContext(l);
        fill(lc, 1, 1, 0);
        CGContextFillEllipseInRect(lc, CGRectMake(0, 0, 16, 16));
        CGContextDrawLayerAtPoint(c, CGPointMake(0, 0), l);
        CGContextDrawLayerInRect(c, CGRectMake(32, 32, 32, 32), l);
        CGSize s = CGLayerGetSize(l);
        printf("layer %.0fx%.0f\n", s.width, s.height);
        show("layer", m, 8, 8);
        show("layer", m, 0, 0);
        show("layer scaled", m, 48, 48);
        show("outside", m, 20, 20);
        CGLayerRelease(l);
        CGContextRelease(c);
        free(m);
    }

    /* PDF through a consumer, read back */
    {
        CGDataConsumerCallbacks cc = {put, cons_release};
        CGDataConsumerRef dcn;
        CGRect box = CGRectMake(0, 0, 200, 100);
        n_put = 0;
        g_out = CFDataCreateMutable(NULL, 0);
        dcn = CGDataConsumerCreate(NULL, &cc);
        c = CGPDFContextCreate(dcn, &box, NULL);
        for (i = 0; i < 2; i++) {
            CGContextBeginPage(c, &box);
            fill(c, 0, 0, 1);
            CGContextFillRect(c, CGRectMake(10, 10, 50 + i * 20, 30));
            CGContextEndPage(c);
        }
        CGContextRelease(c);
        CGDataConsumerRelease(dcn);
        printf("PDF writes %s, header %.5s\n", n_put > 0 ? "some" : "none", CFDataGetBytePtr(g_out));
        CGDataProviderRef dp = CGDataProviderCreateWithCFData(g_out);
        CGPDFDocumentRef doc = CGPDFDocumentCreateWithProvider(dp);
        printf("PDF pages %zu, page 2 box %.0fx%.0f\n", CGPDFDocumentGetNumberOfPages(doc),
            CGPDFPageGetBoxRect(CGPDFDocumentGetPage(doc, 2), kCGPDFMediaBox).size.width,
            CGPDFPageGetBoxRect(CGPDFDocumentGetPage(doc, 2), kCGPDFMediaBox).size.height);
        unsigned char *mm;
        c = ctx(&mm);
        CGContextDrawPDFPage(c, CGPDFDocumentGetPage(doc, 2));
        show("pdf page 2", mm, 20, 20);
        show("pdf page 2", mm, 5, 5);
        CGContextRelease(c);
        free(mm);
        CGPDFDocumentRelease(doc);
        CGDataProviderRelease(dp);
        CFRelease(g_out);
    }
    printf("done\n");
    return 0;
}
