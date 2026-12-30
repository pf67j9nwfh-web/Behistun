/* auth.c - Authorization Services without interaction (ppcx test) */
#include <Security/Authorization.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    AuthorizationRef r = NULL, r2 = NULL;
    AuthorizationExternalForm ext;
    OSStatus e;
    AuthorizationItem it = {"system.privilege.admin", 0, NULL, 0};
    AuthorizationRights rs = {1, &it}, *out = NULL;
    AuthorizationItemSet *info = NULL;
    e = AuthorizationCreate(NULL, kAuthorizationEmptyEnvironment, kAuthorizationFlagDefaults, &r);
    printf("AuthorizationCreate -> %d ref %s\n", (int)e, r ? "yes" : "no");
    e = AuthorizationMakeExternalForm(r, &ext);
    printf("MakeExternalForm -> %d\n", (int)e);
    e = AuthorizationCreateFromExternalForm(&ext, &r2);
    printf("CreateFromExternalForm -> %d ref %s\n", (int)e, r2 ? "yes" : "no");
    e = AuthorizationCopyRights(r, &rs, NULL, kAuthorizationFlagExtendRights, &out); /* no interaction: refused */
    printf("CopyRights(admin, no UI) -> %d (want -60007)\n", (int)e);
    if (out) AuthorizationFreeItemSet(out);
    e = AuthorizationCopyInfo(r, NULL, &info);
    printf("CopyInfo -> %d count %u\n", (int)e, info ? (unsigned)info->count : 0);
    if (info) AuthorizationFreeItemSet(info);
    if (r2) AuthorizationFree(r2, 0);
    e = AuthorizationFree(r, kAuthorizationFlagDefaults);
    printf("AuthorizationFree -> %d\n", (int)e);
    return 0;
}
