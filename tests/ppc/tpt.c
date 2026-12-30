/* tpt.c - TransformProcessType of this process (ppcx test) */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    ProcessSerialNumber psn;
    OSStatus e;
    ProcessInfoRec info;
    Str255 nm;
    e = GetCurrentProcess(&psn);
    printf("GetCurrentProcess %d\n", (int)e);
    e = TransformProcessType(&psn, kProcessTransformToForegroundApplication);
    printf("TransformProcessType -> %d\n", (int)e);
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processName = nm;
    e = GetProcessInformation(&psn, &info);
    printf("GetProcessInformation %d mode %08lx\n", (int)e, (unsigned long)info.processMode);
    return 0;
}
