/* mbr.c - PowerPC test for mbr_uid_to_uuid / membership resolution under libSystem. */
#include <stdio.h>
#include <unistd.h>
#include <membership.h>
#include <uuid/uuid.h>

int main(void) {
    uuid_t u, g;
    char s[40];
    id_t id = 0;
    int t = -1, m = -1, e;
    e = mbr_uid_to_uuid(getuid(), u);
    uuid_unparse(u, s);
    printf("uid_to_uuid %d %s\n", e, s);
    e = mbr_uuid_to_id(u, &id, &t);
    printf("uuid_to_id %d id %d type %d\n", e, (int)id, t);
    e = mbr_gid_to_uuid(80, g);
    printf("gid_to_uuid %d\n", e);
    e = mbr_check_membership(u, g, &m);
    printf("admin member %d %d\n", e, m);
    return 0;
}
