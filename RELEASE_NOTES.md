# Behistun Release Notes

## Behistun 1.1.2

A small update to 1.1.1.

* **Helpers that restarted over and over**: on Macs with AMFI turned off (`amfi_get_out_of_my_way=1` in the boot arguments), macOS ended Behistun's PowerPC programs when they asked the system about hardware or for their list of threads (`EXC_GUARD`, `KOBJECT_REPLY_PORT_SEMANTICS` in the crash report). Behistun Subsystem for Classic's `coreservicesd` ended that way every ten seconds. Such requests are now made the way macOS wants them.

---

## Behistun 1.1.1

A small update to 1.1.0.

* **Fonts**: the Mac OS X subsystem's font server has a cache folder of its own. It used to replace macOS's font database, when Behistun was installed and again after logins. A database it left there is removed, and macOS makes a new one, at the latest after the next login. Fonts turned off in Font Book stay off.
* **Secure web sites**: Mac OS X programs that check a site's certificate through OpenSSL, `curl` among them, can connect again. They refused every site.
* **Behistun Subsystem for Classic**: a hang or crash when several threads waited for the same read/write lock.

---

## Behistun 1.1.0

Major feature release adding **Behistun Subsystem for Classic**, bringing Mac OS 9 (68K and PowerPC) applications natively alongside modern macOS apps using Apple's Classic Environment from Mac OS X 10.4 Tiger — with no Snow Leopard installation required.

### Highlights

* **Behistun Subsystem for Classic (Mac OS 9)**:
  * Runs 68K and PowerPC Classic Mac OS applications side by side with modern macOS windows via Apple's Tiger `TruBlueEnvironment` under `ppcx`, with per-app Dock icons, shared clipboard (including full UTF-8 accented character roundtrip), drag-and-drop, Mac OS 9 Real Finder drag outlines, audio, and printing to PDF (`/Users/Shared/Classic Paper` → Preview).
  * **Flexible Tiger import**: Supports the Mac OS X 10.4 Tiger (PowerPC) retail DVD (with a direct Internet Archive link in Setup), the Tiger 4-CD set (Disc 1 + Disc 2 for non-English languages), an existing Tiger disk/partition, or the Tiger Export Kit from a PowerPC Mac.
  * **Mac OS 9 sources**: Setup installs Mac OS 9 from an installer package or a *Mac OS 9 Install Disc.iso*, preselects your language, and links to the Internet Archive. Each installation gets a disk with a name of its own.
  * **Disks mount by themselves** when Classic starts, or when you open an item on them from Behistun Launcher or with a launcher.
  * **Open documents by dropping them** on a Mac OS 9 application's Dock icon, its launcher, or its row in Behistun Launcher.
  * **Mission Control, Show Desktop & multi-Space stability**: Classic windows participate in Mission Control, stay stable during Show Desktop, and no longer ping-pong across Spaces when windows are open on multiple desktops.
  * **Graphics & displays**: Per-session color depth switching (256 colors, Thousands, Millions), 3D graphics (QuickDraw 3D / RAVE / OpenGL via Metal or host OpenGL), multi-display mode switching (up to 16 displays), and MacBook notch-safe menu bar positioning.
  * **Network kill switch**: **File › Disable Network Access** in Behistun Subsystem for Classic (`CLASSIC_NO_NET=1`) completely isolates Mac OS 9 from all network traffic.
* **Behistun Launcher improvements**:
  * **Classic Mac OS app detection & icons**: Automatically discovers 68K and PowerPC Mac OS 9 applications (including in `Applications (Mac OS 9)`) and renders their original Mac OS 9 resource-fork icons. **Make Launcher** gives them a double-clickable launcher; **Patch** is for Mac OS X and Carbon applications only.
  * **Dual-mode Carbon apps**: Control-click or open **App Settings…** to run Carbon apps in Classic (**Open in Classic** / **Always Open in Classic**).
  * **Unified subsystem setup**: Both subsystem installers now ask *"Would you like to set up additional Behistun subsystems?"* on completion, and the subsystem chooser shows `(Already Set Up)` for installed subsystems while still allowing re-runs.
  * **9 (Classic) toolbar button** and **View Latest Release on GitHub…** menu item.
* **Documentation**: Updated `README.md`, `docs/CLASSIC.md`, `docs/COMPATIBILITY.md`, `docs/ARCHITECTURE.md`, `docs/ENVIRONMENT.md`, and `docs/TROUBLESHOOTING.md`.

---

## Behistun 1.0.4 (2026-12-25)

* Fixed an issue where application windows could remain in a frozen state after being minimized to and unminimized from the Dock (follow-up to [#3](https://github.com/pf67j9nwfh-web/Behistun/issues/3)).

---

## Behistun 1.0.3 (2026-12-24)

* Additional fixes for [#1](https://github.com/pf67j9nwfh-web/Behistun/issues/1): improved rendering, keyboard input switching, and **Convert to Paths** for Middle Eastern / right-to-left languages (such as Hebrew and Arabic) in legacy pre-Unicode Carbon applications (including Macromedia FreeHand MX).

---

## Behistun 1.0.2 (2026-12-23)

* Fixed games redrawing at 2x resolution on Retina displays instead of the selected resolution (e.g., selecting 1920×1080 on a Retina display previously rendered at 3840×2160).
* Fixed gamma color profile corruption on the Apple LED Cinema Display (and mixed Retina / non-Retina multi-display setups) when PowerPC applications change display modes or enter full screen.
* Fixed graphics flickering in iWork '09 applications (Pages, Numbers).
* Additional fixes for [#1](https://github.com/pf67j9nwfh-web/Behistun/issues/1) (Middle Eastern language support in legacy Carbon applications).
* Added support for dragging files onto an application's Dock icon to open them in that app (and setting default app handlers in Finder).
* Fixed Installer VISE wizards (such as AppleWorks 6 and Macromedia FreeHand MX) hanging on full-disk scans on modern drives.
* Fixed missing window resize outline indicator in AppleWorks 6.

---

## Behistun 1.0.1 (2026-12-23)

* Resolved GitHub issues [#1](https://github.com/pf67j9nwfh-web/Behistun/issues/1) (Middle Eastern / non-Latin script support in FreeHand MX), [#3](https://github.com/pf67j9nwfh-web/Behistun/issues/3) (apps breaking when minimizing), [#4](https://github.com/pf67j9nwfh-web/Behistun/issues/4) (Colin McRae Rally Mac fullscreen, graphics, and audio crackling), [#5](https://github.com/pf67j9nwfh-web/Behistun/issues/5) (patched apps failing to open), and [#6](https://github.com/pf67j9nwfh-web/Behistun/issues/6) (Retina mode blowing up menu bar drawers).
* Full **iDVD** functionality, including audio encoding and optical DVD burning.
* Expanded and tested international keyboard input and script support across Carbon, Cocoa, Java, and X11 apps: Hebrew, Arabic, Japanese, Chinese (Simplified & Traditional), Korean, Russian, Ukrainian, Georgian, Armenian, French, German, Spanish, Portuguese, and regional dialects such as English (UK).
* Disc images mounted through Behistun Launcher now automatically open in a Finder window.

---

## Behistun 1.0 (2026-12-19)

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

* No Apple software is included with Behistun; you supply your own Mac OS X 10.6 Snow Leopard (or 10.4 Tiger + Mac OS 9 for Classic) install media or exports.
* Built for Apple Silicon Macs running macOS 27 Golden Gate (macOS 11–26 may work but are untested; Intel Macs are unsupported).
* To uninstall, choose **File › Uninstall Behistun** in Behistun Launcher or run `sudo /Library/Behistun/uninstall.sh --system`.
