/* mdsetq: MDItemSetAttribute / MDItemSetAttributes / MDItemRemoveAttribute on an item of a file (Metadata's SPI,
   which iDVD's media browser calls on the items of its queries); what the item answers afterwards. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
extern Boolean MDItemSetAttribute(MDItemRef, CFStringRef, CFTypeRef);
extern Boolean MDItemRemoveAttribute(MDItemRef, CFStringRef);

static void show(MDItemRef it, CFStringRef k) {
    CFTypeRef v = MDItemCopyAttribute(it, k);
    char b[200] = "(none)";
    if (v && CFGetTypeID(v) == CFStringGetTypeID())
        CFStringGetCString(v, b, sizeof b, kCFStringEncodingUTF8);
    else if (v)
        snprintf(b, sizeof b, "(a value)");
    printf("  %s\n", b);
    if (v) CFRelease(v);
}

int main(void) {
    FILE *f = fopen("/tmp/mdsetq.txt", "w");
    MDItemRef it;
    setvbuf(stdout, 0, _IONBF, 0);
    if (f) {
        fputs("mdsetq\n", f);
        fclose(f);
    }
    it = MDItemCreate(NULL, CFSTR("/tmp/mdsetq.txt"));
    printf("item %s\n", it ? "made" : "NULL");
    if (!it) return 0;
    printf("set custom: %d\n", MDItemSetAttribute(it, CFSTR("com_behistun_test"), CFSTR("value one")));
    show(it, CFSTR("com_behistun_test"));
    printf("remove: %d\n", MDItemRemoveAttribute(it, CFSTR("com_behistun_test")));
    show(it, CFSTR("com_behistun_test"));
    printf("display name still there: ");
    show(it, kMDItemFSName);
    CFRelease(it);
    unlink("/tmp/mdsetq.txt");
    return 0;
}
