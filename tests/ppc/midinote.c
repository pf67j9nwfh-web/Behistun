/* midinote.c: CoreMIDI client notifications - client A (with a notifyProc) watches while client B
   creates a virtual source, renames it, and disposes of it; prints the notifications A gets (each kind
   once, in the order first seen), with the added/removed object's type and the changed property's name.
   Only from B's creation on, and only the removal of B's source: the MIDI server reports the endpoints
   of a process that ended just before (difftest's midiloop) a moment later.
   gcc-4.2 -arch ppc -o midinote midinote.c -framework CoreMIDI -framework CoreFoundation */
#include <CoreMIDI/CoreMIDI.h>
#include <stdio.h>
#include <string.h>
static char g_seen[32][96];
static int g_n;
static volatile int g_on;
static MIDIEndpointRef g_src;

static void note(const char *s) {
    int i;
    for (i = 0; i < g_n; i++)
        if (!strcmp(g_seen[i], s)) return;
    if (g_n < 32) strcpy(g_seen[g_n++], s);
}

static void notify(const MIDINotification *m, void *ref) {
    char b[96];
    if (!g_on) return;
    switch (m->messageID) {
    case kMIDIMsgSetupChanged: note("setup changed"); break;
    case kMIDIMsgObjectAdded:
    case kMIDIMsgObjectRemoved: {
        const MIDIObjectAddRemoveNotification *a = (const void *)m;
        if (m->messageID == kMIDIMsgObjectRemoved && a->child != g_src) break;
        snprintf(b, sizeof b, "%s: child type %d, parent type %d",
            m->messageID == kMIDIMsgObjectAdded ? "added" : "removed", (int)a->childType, (int)a->parentType);
        note(b);
        break;
    }
    case kMIDIMsgPropertyChanged: {
        const MIDIObjectPropertyChangeNotification *p = (const void *)m;
        char nm[64] = "";
        if (p->propertyName) CFStringGetCString(p->propertyName, nm, sizeof nm, kCFStringEncodingUTF8);
        snprintf(b, sizeof b, "property changed: type %d, %s", (int)p->objectType, nm);
        note(b);
        break;
    }
    default:
        snprintf(b, sizeof b, "message %d", (int)m->messageID);
        note(b);
        break;
    }
}

static void spin(double s) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, s, false);
}

int main(void) {
    MIDIClientRef a, b;
    MIDIEndpointRef src;
    int i;
    printf("A %d\n", (int)MIDIClientCreate(CFSTR("watcher"), notify, 0, &a));
    spin(1.0);
    g_on = 1;
    printf("B %d\n", (int)MIDIClientCreate(CFSTR("maker"), 0, 0, &b));
    printf("source %d\n", (int)MIDISourceCreate(b, CFSTR("midinote src"), &src));
    g_src = src;
    spin(1.0);
    printf("rename %d\n", (int)MIDIObjectSetStringProperty(src, kMIDIPropertyName, CFSTR("midinote renamed")));
    spin(1.0);
    printf("dispose %d\n", (int)MIDIEndpointDispose(src));
    spin(1.0);
    for (i = 0; i < g_n; i++) printf("%s\n", g_seen[i]);
    MIDIClientDispose(b);
    MIDIClientDispose(a);
    return 0;
}
