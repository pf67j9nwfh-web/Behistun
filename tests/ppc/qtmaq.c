/* qtmaq: the QuickTime Music Architecture - the default note allocator, a General MIDI piano channel, notes played
   with NAPlayNote, an instrument change, the channel's info; Prints errors
   only (QTMAQ_QUIET=0 makes it audible; by default the channel volume is 0). */
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    NoteAllocator na;
    NoteChannel nc = 0;
    NoteRequest nr;
    ComponentResult e;
    int i;
    long quiet = getenv("QTMAQ_QUIET") ? atol(getenv("QTMAQ_QUIET")) : 1;
    setvbuf(stdout, 0, _IONBF, 0);
    EnterMovies();
    na = OpenDefaultComponent(kNoteAllocatorComponentType, 0);
    printf("note allocator %s\n", na ? "opened" : "none");
    if (!na) return 0;
    memset(&nr, 0, sizeof nr);
    nr.info.flags = 0;
    nr.info.polyphony = 4;
    nr.info.typicalPolyphony = 0x00010000;
    e = NAStuffToneDescription(na, 1, &nr.tone);
    printf("stuff tone (GM 1) %ld\n", (long)e);
    e = NANewNoteChannel(na, &nr, &nc);
    printf("new channel %ld, %s\n", (long)e, nc ? "channel" : "none");
    if (!nc) return 0;
    if (quiet) {
        e = NASetNoteChannelVolume(na, nc, quiet == 2 ? 0x0800 : 0);
        printf("volume low: %ld\n", (long)e);
    }
    for (i = 0; i < 4; i++) {
        e = NAPlayNote(na, nc, 60 + 4 * i, 100);
        if (e) printf("note on %d: %ld\n", i, (long)e);
        usleep(250000);
        NAPlayNote(na, nc, 60 + 4 * i, 0);
    }
    printf("notes played\n");
    e = NASetInstrumentNumber(na, nc, 41);
    printf("instrument 41 (violin) %ld\n", (long)e);
    NAPlayNote(na, nc, 67, 100);
    usleep(400000);
    NAPlayNote(na, nc, 67, 0);
    {
        long idx = 0;
        e = NAGetNoteChannelInfo(na, nc, &idx, 0);
        printf("channel info %ld\n", (long)e);
    }
    e = NADisposeNoteChannel(na, nc);
    printf("dispose channel %ld\n", (long)e);
    CloseComponent(na);
    printf("done\n");
    return 0;
}
