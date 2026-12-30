/* icaq - a camera through Image Capture: device list, its files, properties, thumbnail, data, download, deletion.
   Without one it prints what Snow Leopard does; PPCX_ICAFOLDER=folder makes that folder the camera, and the folder
   named by argv[1] receives the first file. gcc -arch ppc icaq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static const char *f4(OSType t) {
    static char b[4][5];
    static int i;
    char *p = b[i++ & 3];
    p[0] = t >> 24;
    p[1] = t >> 16;
    p[2] = t >> 8;
    p[3] = t;
    p[4] = 0;
    return p;
}

static int ncb;

static void cb(ICAHeader *h) {
    ncb++;
}

static ICAObject first;

static void walk(ICAObject o, int d) {
    ICAGetChildCountPB cc = {{0}};
    UInt32 i;
    cc.object = o;
    OSErr e = ICAGetChildCount(&cc, NULL);
    if (e) {
        printf("%*scount %d\n", d, "", e);
        return;
    }
    for (i = 0; i < cc.count; i++) {
        ICAGetNthChildPB n = {{0}};
        ICAGetPropertyByTypePB p = {{0}};
        ICAGetPropertyDataPB g = {{0}};
        char nm[256] = "";
        UInt32 sz = 0;
        n.parentObject = o;
        n.index = i;
        if ((e = ICAGetNthChild(&n, NULL))) {
            printf("child %d\n", e);
            return;
        }
        p.object = n.childObject;
        p.propertyType = kICAPropertyImageFilename;
        e = ICAGetPropertyByType(&p, NULL);
        g.property = p.property;
        g.requestedSize = sizeof nm;
        g.dataPtr = nm;
        if (!e) ICAGetPropertyData(&g, NULL);
        p.propertyType = kICAPropertyImageSize;
        if (!ICAGetPropertyByType(&p, NULL)) {
            g.property = p.property;
            g.requestedSize = 4;
            g.dataPtr = &sz;
            ICAGetPropertyData(&g, NULL);
        }
        printf(
            "%*s%s %s '%s' %u\n", d, "", f4(n.childInfo.objectType), f4(n.childInfo.objectSubtype), nm, (unsigned)sz);
        if (n.childInfo.objectType == kICAFile) {
            if (!first) first = n.childObject;
        } else
            walk(n.childObject, d + 2);
    }
}

int main(int argc, char **argv) {
    ICAGetDeviceListPB dl = {{0}};
    ICACopyObjectPropertyDictionaryPB cd = {{0}};
    CFDictionaryRef d = NULL;
    ICARegisterEventNotificationPB rn = {{0}};
    CFArrayRef a;
    printf("list %d", ICAGetDeviceList(&dl, NULL));
    printf(" object %s\n", dl.object ? "yes" : "no");
    cd.object = dl.object;
    cd.theDict = &d;
    printf("dictionary %d", ICACopyObjectPropertyDictionary(&cd, NULL));
    a = d ? CFDictionaryGetValue(d, CFSTR("devices")) : NULL;
    printf(" devices %d\n", a ? (int)CFArrayGetCount(a) : -1);
    rn.object = 0;
    rn.notifyType = kICAEventDeviceAdded;
    rn.notifyProc = cb;
    rn.object = dl.object;
    printf("register %d\n", ICARegisterEventNotification(&rn, NULL));
    walk(dl.object, 0);
    if (first) {
        ICAGetParentOfObjectPB po = {{0}};
        ICAGetPropertyCountPB pc = {{0}};
        ICAGetNthPropertyPB np = {{0}};
        ICAGetPropertyByTypePB p = {{0}};
        ICAGetPropertyDataPB g = {{0}};
        ICACopyObjectThumbnailPB t = {{0}};
        CFDataRef td = NULL;
        static UInt8 b[200000];
        UInt32 i;
        ICADownloadFilePB df = {{0}};
        FSRef dir, f;
        char path[1024];
        CFDictionaryRef fd = NULL;
        CFNumberRef n;
        SInt32 v = 0;
        HFSUniStr255 u;
        po.object = first;
        printf("parent %d %s\n", ICAGetParentOfObject(&po, NULL), f4(po.parentInfo.objectType));
        pc.object = first;
        ICAGetPropertyCount(&pc, NULL);
        printf("%u properties:", (unsigned)pc.count);
        for (i = 0; i < pc.count; i++) {
            np.object = first;
            np.index = i;
            ICAGetNthProperty(&np, NULL);
            printf(" %s/%s/%u", f4(np.propertyInfo.propertyType), f4(np.propertyInfo.dataType),
                (unsigned)np.propertyInfo.dataSize);
        }
        printf("\n");
        p.object = first;
        p.propertyType = kICAPropertyImageThumbnail;
        printf("thumbnail property %d", ICAGetPropertyByType(&p, NULL));
        g.property = p.property;
        g.requestedSize = sizeof b;
        g.dataPtr = b;
        printf(" %d", ICAGetPropertyData(&g, NULL));
        printf(" %ux%u, %u\n", (unsigned)((ICAThumbnail *)b)->width, (unsigned)((ICAThumbnail *)b)->height,
            (unsigned)((ICAThumbnail *)b)->dataSize);
        p.propertyType = kICAPropertyImageData;
        ICAGetPropertyByType(&p, NULL);
        g.property = p.property;
        g.startByte = 0;
        g.requestedSize = 4;
        printf("data %d", ICAGetPropertyData(&g, NULL));
        printf(" %u bytes %02x%02x\n", (unsigned)g.actualSize, b[0], b[1]);
        t.object = first;
        t.thumbnailFormat = 'png ';
        t.thumbnailData = &td;
        printf("png %d", ICACopyObjectThumbnail(&t, NULL));
        printf(" %s\n", td && CFDataGetLength(td) > 100 && CFDataGetBytePtr(td)[1] == 'P' ? "right" : "wrong");
        cd.object = first;
        cd.theDict = &fd;
        ICACopyObjectPropertyDictionary(&cd, NULL);
        n = fd ? CFDictionaryGetValue(fd, CFSTR("dataSize")) : NULL;
        if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &v);
        printf("dictionary size %d\n", (int)v);
        if (argc > 1 && !FSPathMakeRef((UInt8 *)argv[1], &dir, NULL)) {
            df.object = first;
            df.dirFSRef = &dir;
            df.fileFSRef = &f;
            df.flags = kDeleteAfterDownload | kAdjustCreationDate;
            ncb = 0;
            printf("download %d", ICADownloadFile(&df, cb));
            printf(" callback %d", ncb);
            path[0] = 0;
            FSRefMakePath(&f, (UInt8 *)path, sizeof path);
            printf(" %s\n", strrchr(path, '/') ? strrchr(path, '/') + 1 : "?");
            g.property = p.property;
            printf("gone %d\n", ICAGetPropertyData(&g, NULL));
        }
    }
    return 0;
}
