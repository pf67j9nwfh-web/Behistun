# Behistun Release Notes

## Behistun 1.0

Initial public release of Behistun — a native Apple Silicon (`arm64`) PowerPC translator (`ppcx`) and macOS integration layer for running 32-bit PowerPC Mac OS X applications using Mac OS X 10.6 Snow Leopard system libraries.

### Highlights

* **Native PowerPC-to-ARM64 translation (`ppcx`)**: JIT-compiled 32-bit PowerPC (G4/AltiVec) execution with native macOS system call, Mach, CoreGraphics, CoreAudio, OpenGL (hardware OpenGL and Metal/ANGLE fallback), and framework bridges.
* **Behistun Launcher & Guided Setup**: Graphical launcher and setup wizard that imports Mac OS X 10.6 Snow Leopard dependencies (from an install disc image or Export Kit), applies Apple's Snow Leopard updates, and optionally installs PowerPC Java (1.3.1, 1.4.2, 1.5.0) and Leopard iDVD/ProKit support.
* **Full macOS Desktop Integration**:
  * **Mission Control, Spaces, and window snapping**: PowerPC windows participate in Mission Control, keep native drop shadows, support drag-to-edge left/right/full-screen snapping with unsnap size restoration, track focus across Spaces and multi-display menu bars, and update through a zero-copy `IOSurface` backing.
  * **HiDPI / Retina rendering**, native clipboard sync, drag-and-drop, Quick Look thumbnails in Open/Save panels, Spotlight search, iCloud Drive (via iDisk), and global Carbon hot keys.
  * **Media Browser bridge**: Exposes this Mac's Photos and Music libraries (plus Movies, GarageBand, and Photo Booth) to iWork '09 and iLife '09, exporting HEIC/HEVC on demand.
* **Modern HTTPS (TLS 1.2/1.3)**: Bridges both Security.framework (`SecureTransport`) and `libssl.0.9.8.dylib` clients to modern TLS 1.2/1.3 with automatic SNI from DNS lookups.
* **Broad Application & Game Support**:
  * **Productivity & Creative**: Adobe Creative Suite 2 (Photoshop, Illustrator, InDesign, ImageReady, Version Cue), Microsoft Office 2004 (Word, Excel, PowerPoint, Entourage), iWork '09 (Pages, Numbers, Keynote), iLife '09 (iPhoto, GarageBand, iDVD, iWeb), AppleWorks 6, TextWrangler, Hex Fiend, Mactracker, Vue 5 Esprit.
  * **Games & Java**: SimCity 4 Rush Hour, Zoo Tycoon 2, Halo, Bejeweled 2, Build-a-lot 1–4, Kid Pix Deluxe 4, and bundled PowerPC Java 1.3–1.5 applications (including Minecraft 1.2.5 Fast SP).
  * **Hardware & Framework Bridges**: ColorSync live display ICC profiles, CoreMIDI (including Thru connections), Address Book C API, QuickTime SequenceGrabber camera capture (via AVFoundation), Speech Synthesis & Recognition, `IOBluetooth`/`DiscRecording`/`ForceFeedback` queries, and a user-space `AppleSMC` sensor shim.
* **Screen Savers, Preference Panes & HFS Discs**: Run PowerPC screen savers and preference panes, and mount classic HFS disc images.

### Notes

* No Apple software is included with Behistun; you supply your own Mac OS X 10.6 Snow Leopard install disc image (or export from a Snow Leopard Mac).
* Built for Apple Silicon Macs running macOS 27 Golden Gate (macOS 11–26 may work but are untested; Intel Macs are unsupported).
* To uninstall, choose **File › Uninstall Behistun** in Behistun Launcher or run `sudo /Library/Behistun/uninstall.sh --system`.
