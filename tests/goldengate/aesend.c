/* aesend pid|psn|bid PID [FILE|quit]: send kAEOpenDocuments (FILE), kAEQuitApplication or kAEOpenApplication to a
   process, addressed by its pid, its process serial number or its bundle id, and print the result - which ways the
   event system reaches a translated app. Build: clang -o aesend aesend.c -framework CoreServices -framework
   ApplicationServices */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreServices/CoreServices.h>
#include <ApplicationServices/ApplicationServices.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    pid_t pid = argc > 2 ? atoi(argv[2]) : 0;
    AEAddressDesc target;
    AppleEvent ev, reply = {typeNull, 0};
    OSErr e;
    if (!pid) {
        fprintf(stderr, "usage: aesend pid|psn|bid PID [FILE]\n");
        return 2;
    }
    if (!strcmp(mode, "psn")) {
        ProcessSerialNumber psn;
        e = GetProcessForPID(pid, &psn);
        printf("GetProcessForPID -> %d (%u.%u)\n", e, (unsigned)psn.highLongOfPSN, (unsigned)psn.lowLongOfPSN);
        e = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target);
    } else if (!strcmp(mode, "bid")) {
        ProcessSerialNumber psn;
        CFDictionaryRef d;
        CFStringRef b;
        char bid[256] = "";
        GetProcessForPID(pid, &psn);
        d = ProcessInformationCopyDictionary(&psn, kProcessDictionaryIncludeAllInformationMask);
        b = d ? CFDictionaryGetValue(d, kCFBundleIdentifierKey) : 0;
        if (b) CFStringGetCString(b, bid, sizeof bid, kCFStringEncodingUTF8);
        printf("bundle id %s\n", bid);
        e = AECreateDesc(typeApplicationBundleID, bid, strlen(bid), &target);
    } else
        e = AECreateDesc(typeKernelProcessID, &pid, sizeof pid, &target);
    if (e) {
        printf("AECreateDesc %d\n", e);
        return 1;
    }
    int quit = argc > 3 && !strcmp(argv[3], "quit"); /* FILE "quit": send kAEQuitApplication instead */
    e = AECreateAppleEvent(kCoreEventClass,
        quit       ? kAEQuitApplication
        : argc > 3 ? kAEOpenDocuments
                   : kAEOpenApplication,
        &target, kAutoGenerateReturnID, kAnyTransactionID, &ev);
    if (e) {
        printf("AECreateAppleEvent %d\n", e);
        return 1;
    }
    if (argc > 3 && !quit) {
        AEDescList list;
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)argv[3], strlen(argv[3]), false);
        CFDataRef d = CFURLCreateData(0, u, kCFStringEncodingUTF8, true);
        AECreateList(0, 0, false, &list);
        AEPutPtr(&list, 0, typeFileURL, CFDataGetBytePtr(d), CFDataGetLength(d));
        AEPutParamDesc(&ev, keyDirectObject, &list);
    }
    e = AESendMessage(&ev, &reply, kAEWaitReply, 600);
    printf("%s: AESendMessage -> %d\n", mode, e);
    return e ? 1 : 0;
}
