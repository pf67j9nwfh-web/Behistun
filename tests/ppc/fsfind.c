/* fsfind.c: FSFindFolder for the font folders (and a few others) in each domain, and the path the
   FSRef gives back. Run under Snow Leopard's Rosetta and under Behistun and compare.
   gcc -arch ppc -o fsfind fsfind.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

int main(void) {
    static const struct {
        short d;
        const char *n;
    } doms[] = {
        {kSystemDomain, "system"}, {kLocalDomain, "local"}, {kNetworkDomain, "network"}, {kUserDomain, "user"}, {0, 0}};

    static const struct {
        OSType t;
        const char *n;
    } types[] = {{kFontsFolderType, "fonts"}, {kApplicationSupportFolderType, "appsupport"},
        {kPreferencesFolderType, "prefs"}, {0, 0}};

    int i, j;
    for (i = 0; doms[i].n; i++)
        for (j = 0; types[j].n; j++) {
            FSRef r;
            UInt8 p[1024] = "";
            OSErr e = FSFindFolder(doms[i].d, types[j].t, kDontCreateFolder, &r);
            if (!e) FSRefMakePath(&r, p, sizeof p);
            printf("%-8s %-10s %4d %s\n", doms[i].n, types[j].n, e, e ? "" : (char *)p);
        }
    return 0;
}
