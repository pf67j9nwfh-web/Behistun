/* dsapiq: the DirectoryService C API the way Keynote '09 uses it (its "require password to exit the slideshow"
   check): open the service, find the authentication search node, look the current user up (RecordName,
   AppleMetaNodeLocation, AuthenticationHint), read the attributes back with the client-side parsers, then a
   dsDoDirNodeAuth for a user that does not exist (no real account is ever authenticated).
   DSAPIQ_DUMP=1 prints the raw record-list buffer.
   gcc -arch ppc -O1 -o dsapiq dsapiq.c -framework DirectoryService */
#include <DirectoryService/DirectoryService.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>

static const char *code(long e) {
    static char b[32];
    if (e == eDSNoErr) return "ok";
    if (e == eDSAuthUnknownUser || e == eDSAuthFailed || e == eDSRecordNotFound || e == eDSAuthInvalidUserName)
        return "refused";
    snprintf(b, sizeof b, "%ld", e);
    return b;
}

int main(void) {
    tDirReference dr = 0;
    tDirNodeReference nr = 0;
    tDataBufferPtr buf;
    tDataListPtr np = NULL;
    UInt32 n = 0;
    tContextData ctx = 0;
    long e;
    struct passwd *pw = getpwuid(getuid());
    const char *me = pw ? pw->pw_name : "nobody";

    e = dsOpenDirService(&dr);
    printf("dsOpenDirService: %s\n", code(e));
    if (e) return 0;
    buf = dsDataBufferAllocate(dr, 4096);
    e = dsFindDirNodes(dr, buf, NULL, eDSAuthenticationSearchNodeName, &n, &ctx);
    printf("dsFindDirNodes: %s, nodes %u\n", code(e), (unsigned)n);
    if (!e && n) {
        e = dsGetDirNodeName(dr, buf, 1, &np);
        {
            char *p = np ? dsGetPathFromList(dr, np, "/") : NULL;
            printf("search node: %s\n", p ? p : "(none)");
            free(p);
        }
        e = dsOpenDirNode(dr, np, &nr);
        printf("dsOpenDirNode: %s\n", code(e));
    }
    if (nr) {
        tDataListPtr rn = dsBuildListFromStrings(dr, me, NULL);
        tDataListPtr rt = dsBuildListFromStrings(dr, kDSStdRecordTypeUsers, NULL);
        tDataListPtr at = dsBuildListFromStrings(
            dr, kDSNAttrRecordName, kDSNAttrMetaNodeLocation, "dsAttrTypeStandard:AuthenticationHint", NULL);
        UInt32 cnt = 1;
        tContextData c2 = 0;
        e = dsGetRecordList(nr, buf, rn, eDSExact, rt, at, false, &cnt, &c2);
        printf("dsGetRecordList: %s, records %u\n", code(e), (unsigned)cnt);
        if (getenv("DSAPIQ_DUMP")) {
            UInt32 i;
            printf("buffer length %u:", (unsigned)buf->fBufferLength);
            for (i = 0; i < buf->fBufferLength && i < 512; i++)
                printf("%s%02x", i % 32 ? " " : "\n", (unsigned char)buf->fBufferData[i]);
            printf("\n");
        }
        if (!e && cnt) {
            tRecordEntryPtr re = NULL;
            tAttributeListRef al = 0;
            UInt32 i;
            e = dsGetRecordEntry(nr, buf, 1, &al, &re);
            printf("dsGetRecordEntry: %s, attributes %u\n", code(e), re ? (unsigned)re->fRecordAttributeCount : 0);
            for (i = 1; re && i <= re->fRecordAttributeCount; i++) {
                tAttributeValueListRef vl = 0;
                tAttributeEntryPtr ae = NULL;
                tAttributeValueEntryPtr ve = NULL;
                if (dsGetAttributeEntry(nr, buf, al, i, &vl, &ae)) continue;
                if (!strcmp(ae->fAttributeSignature.fBufferData, kDSNAttrRecordName) &&
                    !dsGetAttributeValue(nr, buf, 1, vl, &ve)) {
                    printf("RecordName matches: %s\n", strcmp(ve->fAttributeValueData.fBufferData, me) ? "no" : "yes");
                    dsDeallocAttributeValueEntry(dr, ve);
                } else if (!strcmp(ae->fAttributeSignature.fBufferData, kDSNAttrMetaNodeLocation) &&
                           !dsGetAttributeValue(nr, buf, 1, vl, &ve)) {
                    printf(
                        "metanode starts with /: %s\n", ve->fAttributeValueData.fBufferData[0] == '/' ? "yes" : "no");
                    dsDeallocAttributeValueEntry(dr, ve);
                } else if (!strcmp(ae->fAttributeSignature.fBufferData, "dsAttrTypeStandard:AuthenticationHint"))
                    printf("AuthenticationHint present (%u values)\n", (unsigned)ae->fAttributeValueCount);
                dsCloseAttributeValueList(vl);
                dsDeallocAttributeEntry(dr, ae);
            }
            if (re) {
                dsCloseAttributeList(al);
                dsDeallocRecordEntry(dr, re);
            }
        }
        if (c2) dsReleaseContinueData(nr, c2);
        { /* an account that does not exist: the node must refuse it */
            const char *u = "behistun-no-such-user", *pwd = "x";
            UInt32 ul = strlen(u), pl = strlen(pwd);
            tDataBufferPtr ab = dsDataBufferAllocate(dr, 256), sb = dsDataBufferAllocate(dr, 256);
            tDataNodePtr meth = dsDataNodeAllocateString(dr, kDSStdAuthNodeNativeClearTextOK);
            char *p = ab->fBufferData;
            memcpy(p, &ul, 4);
            memcpy(p + 4, u, ul);
            memcpy(p + 4 + ul, &pl, 4);
            memcpy(p + 8 + ul, pwd, pl);
            ab->fBufferLength = 8 + ul + pl;
            e = dsDoDirNodeAuth(nr, meth, true, ab, sb, NULL);
            printf("dsDoDirNodeAuth unknown user: %s\n", code(e));
            dsDataNodeDeAllocate(dr, meth);
            dsDataBufferDeAllocate(dr, ab);
            dsDataBufferDeAllocate(dr, sb);
        }
        dsDataListDeallocate(dr, rn);
        dsDataListDeallocate(dr, rt);
        dsDataListDeallocate(dr, at);
        free(rn);
        free(rt);
        free(at);
        printf("dsCloseDirNode: %s\n", code(dsCloseDirNode(nr)));
    }
    if (np) {
        dsDataListDeallocate(dr, np);
        free(np);
    }
    dsDataBufferDeAllocate(dr, buf);
    printf("dsCloseDirService: %s\n", code(dsCloseDirService(dr)));
    return 0;
}
