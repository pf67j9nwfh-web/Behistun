/* lsq2: Launch Services lookups apps use for menus and lists - LSOpenFromRefSpec-free. Kind strings, display names,
   item info of a text file / a PDF / an app / a folder, Open With lists (LSCopyApplicationURLsForURL), default
   handlers for URL schemes and content types, role handlers. Results as classes (found / none / count class).
   gcc -arch ppc -o lsq2 lsq2.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <unistd.h>

static const char *cs(CFStringRef s) {
    static char b[4][256];
    static int k;
    char *o = b[k++ & 3];
    if (!s) return "NULL";
    CFStringGetCString(s, o, 256, kCFStringEncodingUTF8);
    return o;
}

int main(void) {
    char tp[64], pp[64];
    FILE *f;
    const char *paths[4];
    int i;
    snprintf(tp, sizeof tp, "/tmp/lsq2.%d.txt", (int)getpid());
    f = fopen(tp, "w");
    fputs("x", f);
    fclose(f);
    snprintf(pp, sizeof pp, "/tmp/lsq2.%d.pdf", (int)getpid());
    f = fopen(pp, "w");
    fputs("%PDF-1.4\n", f);
    fclose(f);
    paths[0] = tp;
    paths[1] = pp;
    paths[2] = "/Applications";
    paths[3] = 0;
    for (i = 0; paths[i]; i++) {
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)paths[i], strlen(paths[i]), false);
        CFStringRef kind = 0, dn = 0;
        LSItemInfoRecord ii;
        CFArrayRef apps;
        LSCopyKindStringForURL(u, &kind);
        LSCopyDisplayNameForURL(u, &dn);
        memset(&ii, 0, sizeof ii);
        LSCopyItemInfoForURL(u, kLSRequestAllInfo, &ii);
        apps = LSCopyApplicationURLsForURL(u, kLSRolesAll);
        printf("%s: kind %s folder %d app %d package %d open-with %s\n",
            i == 0   ? "txt"
            : i == 1 ? "pdf"
                     : "folder",
            kind ? (CFStringGetLength(kind) ? "set" : "empty") : "NULL", (ii.flags & kLSItemInfoIsContainer) != 0,
            (ii.flags & kLSItemInfoIsApplication) != 0, (ii.flags & kLSItemInfoIsPackage) != 0,
            apps ? (CFArrayGetCount(apps) ? "some" : "none") : "NULL");
        (void)dn;
    }
    {
        CFStringRef h = LSCopyDefaultHandlerForURLScheme(CFSTR("http")),
                    m = LSCopyDefaultHandlerForURLScheme(CFSTR("mailto"));
        CFStringRef t = LSCopyDefaultRoleHandlerForContentType(CFSTR("public.plain-text"), kLSRolesAll);
        CFArrayRef all = LSCopyAllRoleHandlersForContentType(CFSTR("public.plain-text"), kLSRolesAll),
                   sch = LSCopyAllHandlersForURLScheme(CFSTR("http"));
        printf("default http %s mailto %s text %s\n", h ? "found" : "NULL", m ? "found" : "NULL", t ? "found" : "NULL");
        printf("all text handlers %s all http handlers %s\n", all ? (CFArrayGetCount(all) ? "some" : "none") : "NULL",
            sch ? (CFArrayGetCount(sch) ? "some" : "none") : "NULL");
        (void)cs;
    }
    {
        CFStringRef mime = 0;
        CFURLRef a = 0;
        printf("app for mime text/html %d\n",
            LSCopyApplicationForMIMEType(CFSTR("text/html"), kLSRolesAll, &a) == 0 && a != 0);
        (void)mime;
    }
    unlink(tp);
    unlink(pp);
    return 0;
}
