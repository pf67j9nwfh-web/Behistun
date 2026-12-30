/* Make two empty files in /Library/Fonts, by path and through the Folder Manager, then remove them with
   argument "rm". (Where they land is checked from outside.) */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    FSRef fonts, f;
    OSErr e;
    UniChar nm[] = {'B', 'h', 'T', 'e', 's', 't', 'F', 'o', 'n', 't', '2', '.', 't', 't', 'f'};
    if (argc > 1 && !strcmp(argv[1], "rm")) {
        printf("unlink path: %d\n", unlink("/Library/Fonts/BhTestFont1.ttf"));
        printf("unlink renamed: %d\n", unlink("/Library/Fonts/BhTestFont3.ttf"));
        if (!FSFindFolder(kLocalDomain, kFontsFolderType, false, &fonts) &&
            !FSMakeFSRefUnicode(&fonts, 15, nm, kTextEncodingUnknown, &f))
            printf("FSDeleteObject %d\n", FSDeleteObject(&f));
        return 0;
    }
    {
        FILE *fp = fopen("/Library/Fonts/BhTestFont1.ttf", "w");
        printf("fopen %s\n", fp ? "ok" : "failed");
        if (fp) fclose(fp);
    }
    {
        FILE *fp = fopen("/Library/Fonts/.BhTmp", "w");
        if (fp) fclose(fp);
        printf("rename %d\n", rename("/Library/Fonts/.BhTmp", "/Library/Fonts/BhTestFont3.ttf"));
    }
    e = FSFindFolder(kLocalDomain, kFontsFolderType, false, &fonts);
    printf("FSFindFolder %d\n", e);
    if (!e) printf("FSCreateFileUnicode %d\n", FSCreateFileUnicode(&fonts, 15, nm, kFSCatInfoNone, NULL, &f, NULL));
    return 0;
}
