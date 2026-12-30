/* midiloop.c: CoreMIDI round trips inside one program - a virtual source (MIDIReceived) read by an input
   port connected to it, and a virtual destination written with MIDISend through an output port; prints
   the bytes each read procedure got. gcc-4.2 -arch ppc -o midiloop midiloop.c -framework CoreMIDI -framework
   CoreFoundation */
#include <CoreMIDI/CoreMIDI.h>
#include <stdio.h>
#include <unistd.h>
static volatile int g_n[2];
static unsigned char g_b[2][64];
static volatile int g_len[2];

static void rd(const MIDIPacketList *pl, void *refCon, void *srcRef) {
    long w = (long)refCon;
    const MIDIPacket *p = &pl->packet[0];
    UInt32 i, k;
    for (i = 0; i < pl->numPackets; i++) {
        for (k = 0; k < p->length && g_len[w] < 64; k++) g_b[w][g_len[w]++] = p->data[k];
        g_n[w]++;
        p = MIDIPacketNext(p);
    }
}

static void send(MIDIEndpointRef src, MIDIPortRef op, MIDIEndpointRef dst, const unsigned char *d, int n) {
    Byte buf[256];
    MIDIPacketList *pl = (MIDIPacketList *)buf;
    MIDIPacket *p = MIDIPacketListInit(pl);
    MIDIPacketListAdd(pl, sizeof buf, p, 0, n, d);
    if (src)
        printf("MIDIReceived %d\n", (int)MIDIReceived(src, pl));
    else
        printf("MIDISend %d\n", (int)MIDISend(op, dst, pl));
}

int main(void) {
    MIDIClientRef cl;
    MIDIPortRef in, out;
    MIDIEndpointRef src, dst;
    int t, w;
    static const unsigned char on[] = {0x90, 0x3c, 0x64, 0x80, 0x3c, 0x00}, cc[] = {0xb0, 0x07, 0x50};
    printf("MIDIClientCreate %d\n", (int)MIDIClientCreate(CFSTR("midiloop"), 0, 0, &cl));
    printf("MIDISourceCreate %d\n", (int)MIDISourceCreate(cl, CFSTR("midiloop src"), &src));
    printf("MIDIDestinationCreate %d\n", (int)MIDIDestinationCreate(cl, CFSTR("midiloop dst"), rd, (void *)1, &dst));
    printf("MIDIInputPortCreate %d\n", (int)MIDIInputPortCreate(cl, CFSTR("in"), rd, (void *)0, &in));
    printf("MIDIOutputPortCreate %d\n", (int)MIDIOutputPortCreate(cl, CFSTR("out"), &out));
    printf("MIDIPortConnectSource %d\n", (int)MIDIPortConnectSource(in, src, 0));
    usleep(200000);
    send(src, 0, 0, on, 6);
    send(0, out, dst, cc, 3);
    for (t = 0; t < 200 && (!g_len[0] || !g_len[1]); t++) usleep(10000);
    for (w = 0; w < 2; w++) {
        int k;
        printf("%s:", w ? "destination" : "input port");
        for (k = 0; k < g_len[w]; k++) printf(" %02x", g_b[w][k]);
        printf("\n");
    }
    {
        CFStringRef nm = 0;
        char b[64] = "";
        MIDIObjectGetStringProperty(dst, kMIDIPropertyName, &nm);
        if (nm) CFStringGetCString(nm, b, sizeof b, kCFStringEncodingUTF8);
        printf("destination name: %s\n", b);
    }
    printf("MIDIClientDispose %d\n", (int)MIDIClientDispose(cl));
    return 0;
}
