# Behistun Release Notes

## Behistun 1.2.2

Fixes for 1.2.1, and one new setting.

* **Behistun Launcher lists more apps**:
  * Every Universal app with PowerPC code is listed, also one with 64-bit Intel code. Before, those were left out on a Mac with Rosetta 2, and could not be added by hand. **Open** runs the PowerPC code. Apps that macOS can open by itself are not patched, by **Patch All** either. **File > List Universal Apps** (it was called List 32-Bit Universal Apps) hides all Universal apps.
  * Xcode 3, and the apps that come with it, are listed once Behistun Setup has installed them (all but Build Applet, which Behistun cannot open). The list is also updated when Setup's window is hidden or goes on to another subsystem.
* **Xcode 3 in the 32-bit subsystem**: Shark, BigTop, Saturn and Reggie SE could not open. If you installed Xcode there with an earlier version, updating alone does not fix them: run Behistun Setup again for that subsystem, check **Install Xcode 3 from its disk image**, and choose your Xcode disk image.
* **Block server names** (**App Settings**, for all apps or one app): a list of servers that old apps should not find, so that they do not hang on online services that no longer exist. Paste names, or lines from a hosts file. Classic uses the list for all apps. The list is empty at first.
* **Behistun Launcher crash**: with its window closed while an app started from it was still open, it crashed when that app quit or when its Dock icon was clicked.
* **Adobe Creative Suite 2's installer** opens again. Since 1.0.2 it stopped with "No Info.plist file in application bundle or no NSPrincipalClass in the Info.plist file, exiting", because Behistun kept it from reading its own disc. The same happened to other installers with "Installer" in their name that look at their own files on a disc, on the Desktop or in Downloads.
* **Installers that ask for an administrator's password**: helper programs with both PowerPC and 32-bit Intel code, or with 64-bit PowerPC code, could not start (`AuthorizationExecuteWithPrivileges failed with status: -60031`), as reported for Adobe Creative Suite 4's installer.
* **Adobe Creative Suite 4's installer** also stopped at later points: it waited for a password while it already ran as administrator, it asked to close a helper of macOS's Safari, and it stayed at "Preparing to Install..." because of macOS's own hidden volumes. It also rejected valid serial numbers, because Behistun failed to open the empty resource fork of files that have none. Where Creative Suite 2 had been installed with Behistun, some steps failed, and Illustrator and Fireworks were left without a license.
* **Adobe Creative Suite 4's apps**: Photoshop hung after its license page, because Adobe's licensing library could not find a system library under its usual name in the 32-bit subsystem. The apps also asked again for the serial number that the installer had stored: a file in the Mac's Library folder that an app may read but not change was replaced with an empty one. Dreamweaver crashed at launch, because the system's version of a library was used in place of its own. In the 32-bit subsystem, a program's own libraries now come before the system's, as on a real Mac. ExtendScript Toolkit CS4 quit after it opened.
* **Older installer packages**: a package could count as failed, although all its files were installed, when macOS could not set a folder's Finder information (GoLive CS2, Office 2008).
* **Microsoft Office 2008**:
  * Its installer reported that it was finished, but had written nothing, because macOS cannot read the information file of its packages. Other older packages with the same kind of file are fixed too, and a package whose file cannot be read at all now fails instead.
  * Its Setup Assistant crashed or stopped at its first page, because Mac OS X's own encryption modules could not be loaded. It also crashed, like Entourage, because Office's database program was not started.
  * PowerPoint's slide shows stayed black, and Entourage's sync program was called damaged.
  * Fonts that are installed in a folder inside the Mac's Fonts folder, such as Office's Calibri and Cambria, are now used by PowerPC apps, after the next login at the latest.
* **Adobe Creative Suite 2 in both PowerPC subsystems**: on a Mac without other Adobe software, its installer put Adobe's shared folder into the subsystem it ran in, instead of the Mac's Library folder. In the other subsystem, Photoshop then reported a program error and InDesign asked for a serial number. New folders that other apps make in the Mac's Library folder are affected in the same way. For a Creative Suite 2 that is already installed, nothing changes.
* **Replacing files in the Library folder**: when an earlier version of Behistun had left a file of an app inside a subsystem, and the same file was also in the Mac's Library folder, installers could not replace it. A part of Adobe Creative Suite 4 was then not registered.
* **Adobe Illustrator CS2** could not export a picture as PNG in the 32-bit subsystem ("The file was not found") when Safari is the default browser, because it could not find Safari. The same goes for other apps that look for the default browser.
* **64-bit subsystem**: after a disk image was mounted, apps that ask for the desktop database, such as Word 2008, could hang at launch. The save dialog of other apps, such as PowerPoint 2008, could hang too.

---

## Behistun 1.2.1

A small update to 1.2.0.

* **Behistun Setup**: choosing the 32-bit PowerPC Mac OS X subsystem now first explains that the 64-bit one runs both 32-bit and 64-bit PowerPC applications, and asks whether to continue. Both can be installed side by side.

---

## Behistun 1.2.0

Adds **Behistun Subsystem for 64-bit PowerPC Mac OS X**, a third subsystem that is independent of the others.

### Highlights

* **64-bit PowerPC subsystem**: runs 64-bit PowerPC programs, and 32-bit ones too, with the libraries of Mac OS X 10.5.8 Leopard. Behistun Setup installs it from a Mac OS X 10.5 install disc, or an export from a Mac running Leopard, and Apple's updates. Java is an option.
  * Universal apps with a 64-bit PowerPC part start with it. Opening a 64-bit-only app offers to run Setup if the subsystem is missing.
  * 64-bit programs can use more than 4 GB of memory, as much as this Mac allows.
  * With both Mac OS X subsystems installed, choose the one to use for all apps or for one app in **App Settings**.
* **Xcode 3.1.4 on today's macOS** (optional, in Setup, from its disk image): Xcode, Interface Builder and the compilers for 32-bit and 64-bit PowerPC and Intel, in either Mac OS X subsystem. It stays inside the subsystem's folder and does not interfere with today's Xcode. `/Library/Behistun/behistun-dev` runs its command-line tools.
  * Not supported: attaching the debugger to an already running program, and QuickTime for Java projects. Projects that build with Ant need the 64-bit subsystem's Xcode.
* **Native macOS menus**: the menu bar menus, pop-up menus, contextual menus and menu bar icons' menus of PowerPC Mac OS X apps are mapped to Golden Gate's native menus across every display. Menus that cannot be mapped still open in the legacy Mac OS X style. To keep the legacy menus for all apps or for one app, turn on **Use legacy Mac OS X menus** in **App Settings**.
* **Network access**, for all apps or one app: everything, the local network, this Mac only, or nothing.
* **Dashboard widgets and screen savers** can use either subsystem (32-bit unless you choose otherwise). Leopard's Dictionary, Address Book, World Clock, iCal and iTunes widgets run with their plug-ins.
* **Use the old encryption libraries**: a setting for apps that must not use this Mac's TLS.
* Fixes for both Mac OS X subsystems: clicking or dragging to choose items from a menu bar icon's menu, colored menu bar icons, menu bar icons that change by only a few pixels, read-write locks, saving over files with extended attributes, and programs that use OpenSSL as a server or use more than basic connect/read/write calls.
* **System Profiler** shows its reports. If you set up the 32-bit subsystem with an earlier version, run Behistun Setup for it again to get them.
* **More hardware and system services** in both: cameras, USB devices, force feedback, disks that appear or are renamed, sleep and power events, compressed sounds in the Sound Manager, and speech voice metadata (gender, language, and sample text).
* **Games**: programs that draw straight to the screen's memory are shown full screen, and a game controller can act as a keyboard (**App Settings**).
* **Full screen**: games that ask for a small screen size, such as Bejeweled 2 with High Resolution off, fill the screen instead of staying a small window. After full screen their window comes back in the middle, not with its title bar above the screen.
* **PowerPC screen savers**: they no longer flicker, those that draw with OpenGL are no longer black, and their options open in a window. Screen savers you already installed are updated too.
* **Programs without an app bundle** that open windows (many ported games and tools) now have menus and support copy and paste with other apps.
* **Fewer "can run in the background" notifications**: macOS announced every background helper again after each update, at the next login, and whenever another subsystem was added. It announces them once more with this update, then only those of a subsystem you add.
* **Behistun Panel**: Flight Tracker's airline and airport lists and its map work.
* **Behistun Subsystem for Classic**: Control Strip, today's encryption for Mac OS 9 programs, and settings for a G4 processor (AltiVec), AppleTalk, a game controller, the clipboard alerts and network access. Clicks and drags right after a quick mouse movement register in the right place. A window dragged to another display in Mission Control stays usable. The Tiger Export Kit no longer stops with "Tiger's files are incomplete".
* **Damaged copies of install discs**: Behistun Setup now refuses a Mac OS X or Classic source whose files have lost their resource forks, and explains why. That happens when a disc is copied file by file; use the original disc image or an Export Kit. Before, such a copy installed, and Classic or older apps such as AppleWorks then failed to open.
* **Also fixed**:
  * Sound Manager sounds longer than 30 seconds were cut off.
  * iPhoto could report that it was already running.
  * MIDI messages sent together in one list could arrive damaged.
  * Behistun Setup could not install twice without being reopened.
  * PowerPC widgets did not come back after their helper quit, and closing a Unity widget could crash that helper.
  * Programs that draw with OpenGL from several threads could hang, and some OpenGL programs crashed on Macs with XQuartz.
  * Uninstalling left Behistun Panel and Behistun Media open.
  * macOS could say that "Behistun Subsystem for Classic" was prevented from modifying apps while Classic started.
  * Leopard `ATS` could crash when growing its shared glyph cache on Macs with many installed fonts.
  * Menu bar icon titles (such as AppleWorks 6's Scripts icon) were clipped on notched MacBook displays.
  * Full-screen game exits no longer reset ColorSync gamma tables unless `PPCX_GAMMA_SET=1` is enabled.

---

## Behistun 1.1.2

A small update to 1.1.1.

* **Helpers that restarted over and over**: on Macs with AMFI turned off (`amfi_get_out_of_my_way=1` in the boot arguments), macOS ended Behistun's PowerPC programs when they asked the system about hardware or for their list of threads (`EXC_GUARD`, `KOBJECT_REPLY_PORT_SEMANTICS` in the crash report). Behistun Subsystem for Classic's `coreservicesd` ended that way every ten seconds. Such requests are now made the way macOS wants them.

---

## Behistun 1.1.1

A small update to 1.1.0.

* **Fonts**: the Mac OS X subsystem's font server now uses a dedicated cache folder. It used to replace macOS's font database, when Behistun was installed and again after logins. A database it left there is removed, and macOS makes a new one, at the latest after the next login. Fonts turned off in Font Book stay off.
* **Secure web sites**: Mac OS X programs that check a site's certificate through OpenSSL, `curl` among them, can connect again. They refused every site.
* **Behistun Subsystem for Classic**: a hang or crash when several threads waited for the same read/write lock.

---

## Behistun 1.1.0

Major feature release adding **Behistun Subsystem for Classic**, bringing Mac OS 9 (68K and PowerPC) applications natively alongside modern macOS apps using Apple's Classic Environment from Mac OS X 10.4 Tiger — with no Snow Leopard installation required.

### Highlights

* **Behistun Subsystem for Classic (Mac OS 9)**:
  * Runs 68K and PowerPC Classic Mac OS applications side by side with modern macOS windows via Apple's Tiger `TruBlueEnvironment` under `ppcx`, with per-app Dock icons, shared clipboard (including full UTF-8 accented character roundtrip), drag-and-drop, Mac OS 9 Real Finder drag outlines, audio, and printing to PDF (`/Users/Shared/Classic Paper` → Preview).
  * **Flexible Tiger import**: Supports the Mac OS X 10.4 Tiger (PowerPC) retail DVD (with a direct Internet Archive link in Setup), the Tiger 4-CD set (Disc 1 + Disc 2 for non-English languages), an existing Tiger disk/partition, or the Tiger Export Kit from a PowerPC Mac.
  * **Mac OS 9 sources**: Setup installs Mac OS 9 from an installer package or a *Mac OS 9 Install Disc.iso*, preselects your language, and links to the Internet Archive. Each installation gets a uniquely named disk.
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
