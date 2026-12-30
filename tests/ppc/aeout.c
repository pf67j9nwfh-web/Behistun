/* aeout.c - Apple Events to another process: 'misc'/'actv' (activate) and a Get Data of the Finder's
   startup disk's name ('core'/'getd'), addressed by signature 'MACS', waiting for the reply.
   Rosetta (Snow Leopard): both PASS. Build: gcc -arch ppc -mmacosx-version-min=10.4 -o aeout aeout.c -framework Carbon
 */
#include <Carbon/Carbon.h>
#include <stdio.h>

static OSErr send(AEEventClass cl, AEEventID id, AEDesc *obj, AppleEvent *reply) {
    OSType sig = 'MACS';
    AEAddressDesc a;
    AppleEvent ev;
    OSErr e;
    AECreateDesc(typeApplSignature, &sig, sizeof sig, &a);
    e = AECreateAppleEvent(cl, id, &a, kAutoGenerateReturnID, kAnyTransactionID, &ev);
    if (!e && obj) e = AEPutParamDesc(&ev, keyDirectObject, obj);
    if (!e) e = AESendMessage(&ev, reply, kAEWaitReply | kAENeverInteract, 600);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&a);
    return e;
}

int main(void) {
    AppleEvent r1 = {typeNull, 0}, r2 = {typeNull, 0};
    AEDesc null = {typeNull, 0}, disk, prop;
    OSErr e1, e2, ee = 0;
    char name[256] = "";
    DescType t = 'sdsk', p = 'pnam';
    Size sz = 0;
    e1 = send('misc', 'actv', NULL, &r1);
    printf("RESULT activate %s err %d\n", e1 == 0 ? "PASS" : "FAIL", e1);
    CreateObjSpecifier('prop', &null, formPropertyID, &(AEDesc){0}, false, &disk);
    {
        AEDesc k;
        AECreateDesc(typeType, &t, sizeof t, &k);
        CreateObjSpecifier(typeProperty, &null, formPropertyID, &k, true, &disk);
    }
    {
        AEDesc k;
        AECreateDesc(typeType, &p, sizeof p, &k);
        CreateObjSpecifier(typeProperty, &disk, formPropertyID, &k, true, &prop);
    }
    e2 = send('core', 'getd', &prop, &r2);
    if (!e2) {
        DescType rt;
        ee = AEGetParamPtr(&r2, keyDirectObject, typeUTF8Text, &rt, name, sizeof name - 1, &sz);
        if (!ee) name[sz] = 0;
    }
    printf(
        "RESULT getd %s err %d, reply err %d, \"%s\"\n", e2 == 0 && ee == 0 && name[0] ? "PASS" : "FAIL", e2, ee, name);
    return 0;
}
