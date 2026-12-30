/* pstopdf in.ps out.pdf: Mac OS 9's print jobs are PostScript, and macOS no longer converts that. Mac OS X 10.6's
   converter does (PSNormalizer, through Core Graphics; Behistun has it). A PowerPC program for Behistun; exit status 0
   if there is a PDF. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

static void message(void *info, CFStringRef m) {
    char b[1024];
    if (CFStringGetCString(m, b, sizeof b, kCFStringEncodingUTF8) && b[0] != '/' /* its list of fonts */)
        fprintf(stderr, "[pstopdf] %s\n", b);
}

int main(int argc, char **argv) {
    CGPSConverterCallbacks cb;
    CGPSConverterRef c;
    CGDataProviderRef in;
    CGDataConsumerRef out;
    CFURLRef i, o;
    bool ok;
    if (argc != 3) {
        fprintf(stderr, "usage: pstopdf in.ps out.pdf\n");
        return 2;
    }
    memset(&cb, 0, sizeof cb);
    cb.noteMessage = message;
    i = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)argv[1], strlen(argv[1]), false);
    o = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)argv[2], strlen(argv[2]), false);
    in = CGDataProviderCreateWithURL(i);
    out = CGDataConsumerCreateWithURL(o);
    c = CGPSConverterCreate(0, &cb, 0);
    if (!in || !out || !c) {
        fprintf(stderr, "[pstopdf] %s\n", !in ? "can't read the job" : !out ? "can't write the PDF" : "no converter");
        return 1;
    }
    ok = CGPSConverterConvert(c, in, out, 0);
    CGDataConsumerRelease(out);
    return ok ? 0 : 1;
}
