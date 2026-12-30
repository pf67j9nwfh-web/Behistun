/* gdevq: QuickDraw graphics devices and the Display Manager, as games and older Carbon apps read the screen:
   GetMainDevice / GetDeviceList / GetNextDevice, gdRect and pixel depth, HasDepth, DMGetFirstScreenDevice /
   DMGetNextScreenDevice, DMGetDisplayIDByGDevice, GetGDevice / SetGDevice, compared with Quartz's display list.
   Facts only (screen sizes differ between machines).
   gcc -arch ppc -O1 -o gdevq gdevq.c -framework Carbon -framework ApplicationServices */
#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(void) {
    GDHandle mg, gd;
    int n = 0, dm = 0;
    CGDirectDisplayID ids[16];
    CGDisplayCount cnt = 0;
    Rect r;
    CGRect b;
    setvbuf(stdout, NULL, _IONBF, 0);
    mg = GetMainDevice();
    printf("main device %s\n", mg ? "yes" : "no");
    if (!mg) return 0;
    r = (**mg).gdRect;
    b = CGDisplayBounds(CGMainDisplayID());
    printf("main rect at 0,0 %d, size = main display's %d\n", r.left == 0 && r.top == 0,
        (r.right - r.left) == (int)b.size.width && (r.bottom - r.top) == (int)b.size.height);
    printf("main pixel depth %d, HasDepth 32 %d\n", (int)(**(**mg).gdPMap).pixelSize, HasDepth(mg, 32, 0, 0) != 0);
    for (gd = GetDeviceList(); gd; gd = GetNextDevice(gd)) n++;
    CGGetActiveDisplayList(16, ids, &cnt);
    printf("devices %d, Quartz displays %u, same %d\n", n, (unsigned)cnt, n == (int)cnt);
    for (gd = DMGetFirstScreenDevice(dmOnlyActiveDisplays); gd; gd = DMGetNextScreenDevice(gd, dmOnlyActiveDisplays))
        dm++;
    printf("Display Manager screens %d, same %d\n", dm, dm == n);
    {
        DisplayIDType id = 0;
        OSErr e = DMGetDisplayIDByGDevice(mg, &id, false);
        printf("display id of the main device: %d, nonzero %d\n", (int)e, id != 0);
    }
    {
        GDHandle cur = GetGDevice();
        SetGDevice(mg);
        printf("current is main %d\n", GetGDevice() == mg);
        SetGDevice(cur);
    }
    {
        long resp = 0;
        Gestalt(gestaltDisplayMgrAttr, &resp);
        printf("Gestalt Display Manager present %d\n", (int)(resp & 1));
    }
    printf("done\n");
    return 0;
}
