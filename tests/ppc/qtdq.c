/* QuickTime graphics importers for images in memory and behind URLs (GetGraphicsImporterForDataRef):
   a handle data reference, a pointer data reference and a file URL, for each sample (run from tests/ppc:
   imgfmt/sample.*). 10.6 has no importer for HEIC or AVIF. */
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static void report(const char *what, const char *kind, OSErr e, GraphicsImportComponent gi) {
    Rect r = {0, 0, 0, 0};
    if (!e && gi) GraphicsImportGetNaturalBounds(gi, &r);
    printf("%s %s: %s", what, kind, e || !gi ? "no importer" : "importer");
    if (!e && gi) printf(", %dx%d", r.right - r.left, r.bottom - r.top);
    printf("\n");
    if (gi) CloseComponent(gi);
}

int main(void) {
    const char *names[] = {"png", "jpg", "heic", "avif", 0};
    int i;
    EnterMovies();
    for (i = 0; names[i]; i++) {
        char path[256], full[PATH_MAX], url[PATH_MAX + 16];
        FILE *f;
        long n;
        char *buf;
        OSErr e;
        GraphicsImportComponent gi;
        snprintf(path, sizeof path, "imgfmt/sample.%s", names[i]);
        if (!(f = fopen(path, "rb"))) {
            printf("%s: missing\n", names[i]);
            continue;
        }
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        rewind(f);
        buf = malloc(n);
        fread(buf, 1, n, f);
        fclose(f);
        {
            Handle data = NewHandle(n), ref = NULL;
            memcpy(*data, buf, n);
            PtrToHand(&data, &ref, sizeof(Handle));
            gi = NULL;
            e = GetGraphicsImporterForDataRef(ref, HandleDataHandlerSubType, &gi);
            report(names[i], "handle", e, gi);
            DisposeHandle(ref);
            DisposeHandle(data);
        }
        {
            PointerDataRefRecord rec;
            Handle ref = NULL;
            rec.data = buf;
            rec.dataLength = n;
            PtrToHand(&rec, &ref, sizeof rec);
            gi = NULL;
            e = GetGraphicsImporterForDataRefWithFlags(ref, PointerDataHandlerSubType, &gi, 0);
            report(names[i], "pointer", e, gi);
            DisposeHandle(ref);
        }
        if (realpath(path, full)) {
            Handle ref;
            snprintf(url, sizeof url, "file://%s", full);
            ref = NewHandle(strlen(url) + 1);
            memcpy(*ref, url, strlen(url) + 1);
            gi = NULL;
            e = GetGraphicsImporterForDataRef(ref, URLDataHandlerSubType, &gi);
            report(names[i], "url", e, gi);
            DisposeHandle(ref);
        }
        free(buf);
    }
    return 0;
}
