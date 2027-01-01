# Compatibility

Behistun 1.2.2 runs 32-bit and 64-bit PowerPC Mac OS X applications and classic Mac OS 9 applications (68K and PowerPC) on Apple silicon (`arm64`) using `ppcx`:

- **Behistun Subsystem for 32-bit PowerPC Mac OS X** uses Mac OS X 10.6.8 Snow Leopard system libraries.
- **Behistun Subsystem for 64-bit PowerPC Mac OS X** uses Mac OS X 10.5.8 Leopard system libraries, and runs 32-bit programs too.
- **Behistun Subsystem for Classic** uses Apple's Classic Environment from Mac OS X 10.4 Tiger together with Mac OS 9.1 or later (see [CLASSIC.md](CLASSIC.md)).

None of the subsystems requires another. Tested on macOS 27 "Golden Gate" (both bare-metal Apple silicon Macs and virtual machines). OpenGL uses host hardware OpenGL when available, with an automatic `gl4es`/ANGLE-to-Metal path in virtual machines and environments without hardware OpenGL.

> **Note:** Intel-only 32-bit (`i386`) applications are not supported at this time.

---

## Status Legend

- **Works** — Core workflows, UI, input, rendering, and saving/opening work reliably.
- **Opens** — Starts and shows its windows; nothing more was tried.
- **Partly works** — Launches and is usable for many tasks, with notable limitations noted below.
- **Does not run** — Fails to start or stops before reaching a usable state.
- **Not supported** — Outside Behistun's scope (e.g., kernel-driver-dependent DRM or hardware dongles).

---

## Productivity & Office

| Application | Type | Status | Notes |
|---|---|---|---|
| **Pages '09** | Cocoa | Works | Editing, formatting, 3D charts, Inspector, Fonts & Colors panels, Media Browser (Photos/Music/Movies), Word `.doc`/PDF export, full-screen mode, Dock file drops, and Dock minimize/unminimize all work. Welcome screen is blank (its online content is gone). |
| **Keynote '09** | Cocoa | Works | Theme Chooser previews, slideshows (including OpenGL transitions and Flame builds), 3D charts, Media Browser, PowerPoint `.ppt` import/export, and image copy/paste work. |
| **Numbers '09** | Cocoa | Works | Spreadsheets, formulas, live chart recalculation, Media Browser, and Excel `.xls` import/export work. |
| **AppleWorks 6.2.9** | Carbon CFM | Works | Runs in Mac OS X PowerPC or Classic. Word processing, drawing, painting, and spreadsheets work, with live window resize outlines, scroll wheel/trackpad scrolling, QuickDraw printing, Scripts menu, Dock file drops, and Dock minimize/unminimize. Its HFS installer disc mounts via Behistun Launcher's **Mount Disc Image** (see [HFS_DISCS.md](HFS_DISCS.md)). |
| **Microsoft Word, Excel & PowerPoint 2004** | Carbon CFM | Works | Project Gallery, editing, saving/reopening, VBA macros & Visual Basic Editor, PowerPoint slideshows, **Insert › Object** (all seven OLE object types), Office Help viewer, and Finder/Dock document opening work. Requires access to `~/Documents/Microsoft User Data` when prompted by macOS. |
| **Microsoft Entourage 2004** | Carbon CFM | Works | Mail, address book, calendar, notes, alerts, and Office Help viewer work. Live mail server sync has not been tested. |
| **Office 2004 Equation Editor** | Carbon CFM | Works | Launches and edits equations; finds its `MT Extra` font in `~/Library/Fonts`. |
| **Microsoft Word, Excel & PowerPoint 2008** (12.0.0; Universal, PPC slice) | Carbon + Cocoa | Works | Needs Behistun 1.2.2. In both Mac OS X subsystems. Its installer (used in the 32-bit one) and Setup Assistant, new and existing `.docx`, `.xlsx` and `.pptx` documents, typing, saving, reopening, the Toolbox, Excel formulas and charts, PowerPoint slide shows, and **Save as PDF** work. When two Office programs are opened at the same moment, one can say that there is a problem with the Office database; click OK, it works normally afterwards. The first start after installing can stay at "Optimizing font menu performance" for about a minute. |
| **Microsoft Entourage 2008** (12.0.0; Universal, PPC slice) | Carbon + Cocoa | Works | Needs Behistun 1.2.2. In both Mac OS X subsystems. Tested without a mail account: drafts, notes and tasks are kept. Sending and receiving mail were not tested. |
| **TextWrangler 3** | Cocoa | Works | Editing, Finder/`open` document launch, printing, and **PDF › Save as PDF** work. |
| **Evernote 2.2.3** (Universal, PPC slice) | Cocoa (GC) | Works | Main window, note editing, bundled `EvernoteHelper`, and live spell checking (via translated Snow Leopard `AppleSpell`) work. Requires `usr/share/langid` in the Snow Leopard export. |

---

## Creative, Media & Design

The Creative Suite 2 and 4 programs are 32-bit programs, and were tested in both Mac OS X subsystems with Behistun 1.2.2. The results are the same in both, unless a note says otherwise.

**Creative Suite 2 with Adobe's activation:** Photoshop, Illustrator, InDesign, GoLive and Bridge from discs whose copies must be activated (tested: the education edition, in the 32-bit subsystem) stop at launch with *FLEXnet Activation toolkit runtime error 27*, because macOS refuses what their copy protection asks for. The entries below are for copies without it.

| Application | Type | Status | Notes |
|---|---|---|---|
| **Photoshop CS2** | Carbon | Works | Run through a Behistun launcher (macOS blocks direct launch of CS2 bundles). New/Open dialogs, painting with brush outline cursors, type layers, live filter previews (Gaussian Blur, Levels), zoom/scroll, printing, and PSD save work. A script with 15 steps on a 60 MB picture (filters, resizing, CMYK, saving as PSD and TIFF) gives identical pictures in both subsystems. |
| **Illustrator CS2** | Carbon | Works | Run through a Behistun launcher. New documents, vector drawing, text, clipboard sync, toolbox selection, printing, scripts, PNG and PDF export, and Adobe Help Center work. |
| **InDesign CS2** | Carbon | Works | Run through a Behistun launcher. Fonts, swatches, Place, tables, scripts, Export to PDF, printing, clipboard sync, Save/Open, and Hide (`Cmd+H`) work. |
| **ImageReady CS2** | Carbon | Works | Toolbar, palettes, brush outline cursors, and Optimized/2-Up/4-Up previews work. |
| **GoLive CS2** | Carbon | Works | Page editing, clipboard sync, and opening documents from Finder/drag-and-drop work. |
| **Adobe Help Center (CS2)** | Carbon | Works | Launches standalone or from CS2 Help menus and displays help content. It can show "Certificate signer not found", about Adobe's old server. |
| **Adobe Creative Suite 2 Installer** | Carbon + pkg | Works | Needs Behistun 1.2.2. The full 4-disc suite installs in either subsystem (serial, license, and component packages), and its programs then open in both. During the installation macOS can ask for a password for the Finder, because Adobe makes an alias of its color profiles in the Library folder; the installation also finishes if you click Cancel. Afterwards, Adobe's licensing helper ("Adobe LM Service") can keep using the processor until you restart the Mac; the programs do not need it. |
| **Version Cue CS2** | Daemon + PrefPane | Experimental | Preference pane and server controls/web admin run with optional PowerPC Java 5 and the Behistun system service (see [VERSION_CUE.md](VERSION_CUE.md)). |
| **ExtendScript Toolkit (CS2)** | Carbon | Partly works | Editor, console, and data browser work; executing a script currently hangs in "running". |
| **Adobe Bridge (CS2)** | Carbon | Does not run | Stops at startup with *FLEXnet Activation toolkit runtime error 27* in Adobe's licensing runtime. |
| **Acrobat 7 Professional & Distiller 7 (CS2)** | Carbon | Does not run | Rejects CS2 serial numbers during *Personalize Your Software*. |
| **Adobe Creative Suite 4 Installer** (Master Collection) | Installer | Works | Needs Behistun 1.2.2. The complete suite installs from its two discs in the 32-bit subsystem, and accepts its serial number. In the 64-bit subsystem a small part of the suite was installed. The window that asks for an administrator's password was not tested. |
| **Photoshop CS4** (Universal, PPC slice) | Carbon | Works | Opens with its license. The script used for Photoshop CS2 gives identical pictures in both subsystems, and saves PSD and TIFF. |
| **Illustrator CS4** (Universal, PPC slice) | Carbon | Works | A script that draws 6,000 shapes and 100 texts, and PNG and PDF export, work. |
| **InDesign CS4** (Universal, PPC slice) | Carbon | Works | A script that makes a document with styles, a table and a placed picture, exports it as PDF and saves it, works. |
| **Dreamweaver, Flash, Fireworks, Contribute, Bridge, Extension Manager, Media Encoder & Pixel Bender Toolkit (CS4)** (Universal, PPC slice) | Carbon / Cocoa | Opens | Dreamweaver needs Behistun 1.2.2. |
| **Acrobat 9 Pro & Distiller 9 (CS4)** (Universal, PPC slice) | Carbon | Opens | The PDF printer and the additions for Safari are not installed. At its first start Acrobat wants to repair them: click Don't Allow in the password window, then press Esc in the Repair Setup window. |
| **Device Central CS4** (Universal, PPC slice) | Carbon | Opens | Reports that there is no online library (Adobe's server is gone). |
| **ExtendScript Toolkit CS4** (Universal, PPC slice) | Carbon | Opens | Needs Behistun 1.2.2. |
| **Version Cue CS4** server | Daemon | Does not run | Its installer registers it in a folder that macOS no longer has. |
| **Macromedia FreeHand MX** (including Hebrew / ME build) | Carbon CFM | Works | Installer VISE runs cleanly (with accelerated disk scan and `/Library` write overlay). Vector drawing, floating palettes, keyboard input-source switching, non-Latin & Hebrew typing, and Adobe-named MacHebrew Type 1 fonts (including **Text › Convert to Paths**) all work. |
| **iDVD '09 (iDVD 7)** | Cocoa + OpenGL | Works | Requires the optional **iDVD Support** (Leopard `ProKit`) import in Behistun Setup. Theme previews, Metal/OpenGL rendering, audio/video encoding, disc image creation, and optical DVD burning (via bridged `SCSITaskLib` / SuperDrive) work. |
| **iPhoto '09** | Cocoa | Works | Launches, browses libraries, and displays photos cleanly. |
| **GarageBand '09** | Cocoa + CoreAudio | Works | Project creation, playback, and CoreAudio/CoreMIDI integration work. |
| **iWeb '09** | Cocoa | Works | Page canvas drawing, editing, and saving work. Welcome screen is blank (online content). |
| **Blender 2.63 & `blenderplayer`** | Cocoa + OpenGL + OpenAL | Works | Modeling, modifiers, edit mode, materials, keyframe animation, particles, ray-traced Blender Internal rendering, OpenGL 3D viewport, and Blender Game Engine (Bullet physics, GLSL/multitexture) all pass automated verification. |
| **Vue 5 Esprit** | Mach-O PPC + OpenGL | Works | Installer runs; its serial number is accepted and kept; Top/Side/Front/Main textured camera views and menus work. Copy `samples 1` beside the app if opening sample scenes directly from the CD. |
| **Kid Pix Deluxe 4** | Carbon CFM | Works | Installer runs (mount its HFS partition via Behistun Launcher). Automatically reports a 16-bit display (`OAH_GD_DEPTH=16`), bridges Speech Manager voices and Sound Manager microphone recording, and plays Flash animated stickers. |
| **ScreenFlow 1.5.4** (Universal, PPC slice) | Cocoa (GC) | Partly works | Menus, dialogs, and `ScreenFlowHelper` launch, but recording fails (helper crashes in audio-level timer, and macOS removed full-screen OpenGL screen capture contexts in 10.7; system audio also requires the `VaraAudio` kext). |
| **Logic Platinum 5.4** | Carbon CFM | Not supported | Installer VISE installs cleanly (leave the two driver checkboxes unticked), but the app requires the Emagic XSKey USB dongle whose PowerPC kernel driver cannot load on modern macOS. |

---

## Games

| Game | Type | Status | Notes |
|---|---|---|---|
| **Halo: Combat Evolved 2.0.4** (Universal, PPC slice) | Carbon + AGL | Works | Passes CD check with the *Halo Universal* disc image mounted, plays intro movies, renders main menu and campaign levels accurately (Pixel + Vertex Shaders) at up to its 30 fps cap. Menu navigation uses arrow keys and keypad Enter (as on Rosetta). |
| **SimCity 4 Rush Hour** | Carbon + OpenGL | Works | Windowed and full-screen play, region view, cities, depth-sorted props/vehicles, intro movies, sound effects, and music (`APlayer`) work on both host OpenGL and Metal. |
| **Zoo Tycoon 2** | Carbon + OpenGL | Works | Intro movies, menus, zoo gameplay, in-game resolution switching (up to 2560×1440; 5K crashes the game's own engine), custom QuickDraw cursors, pointer warping, and clean exit work. Captures only the main display in multi-monitor setups and restores it on quit. |
| **Colin McRae Rally Mac** | Carbon + OpenGL | Works | Windowed and full-screen play, textures, audio, and keyboard input work on both bare-metal OpenGL and Metal (up to 1920×1080; 1440p–5K crashes the game's own engine when loading a stage). |
| **Minecraft 1.2.5 Fast SP** (PowerPC Java) | Java | Works | Runs under optional PowerPC Java 5 (compiled mixed mode) with playable gameplay and audio. |
| **Build-a-lot 1, 2, 3 & 4** | Carbon + OpenGL | Works | Full-screen and windowed play, resolution scaling with mapped mouse input, animated transitions, and `Cmd+H` / `Cmd+Tab` hiding work. |
| **Bejeweled 2** | Carbon | Works | Gameplay, menus, sound, and music work. Mount its hybrid HFS CD via Behistun Launcher's **Mount Disc Image**. |
| **Quinn 3.5.7** | Cocoa | Works | Gameplay, audio, and Dock minimize/unminimize work. |
| **G4 Quasar, Reactor, Supernova, Event Horizon & Fractal Explorer** | OpenGL | Works | Smooth rendering, menus, and window management. |

---

## Classic Environment (Mac OS 9)

Requires **Behistun Subsystem for Classic** (see [CLASSIC.md](CLASSIC.md)). Both 68K and PowerPC Mac OS 9 applications run side-by-side with macOS apps, each with its own Dock icon.

| Application / Feature | Type | Status | Notes |
|---|---|---|---|
| **SimpleText, Key Caps, Mac OS 9 Finder & Control Panels** | Classic (68K & PPC) | Works | Runs seamlessly alongside macOS apps with Dock proxy icons, clipboard sync, and drag-and-drop. |
| **Internet Explorer 5 (Mac OS 9) & Classic networking** | Classic PPC | Works | User-space TCP/UDP/ICMP/ARP networking shares the Mac's network connection without kernel extensions, with a choice in the Launcher's Settings for All Apps: everything, the local network, this Mac only, or nothing. |
| **Classic 256-color / Thousands-of-colors & full-screen games** | Classic (68K & PPC) | Works | Supports 1-bit through 32-bit color depths (automatic or manual in the Classic window), multi-display mode switching (up to 16 displays, up to 3840 px wide), held-key input, and MacBook notch-safe menu bar positioning. |
| **Classic 3D (OpenGL & QuickDraw 3D RAVE)** | Classic PPC | Works (slow) | Renders accurately via Metal or host OpenGL, though significantly slower than native PowerPC GPU hardware. |
| **Classic Printing (`Classic Paper`)** | Classic | Works | PostScript jobs from LaserWriter 8 are converted to PDF in `/Users/Shared/Classic Paper` and opened in Preview (works even without Snow Leopard installed). |
| **Classic Disks & Volumes** | Classic | Works | Sees Mac OS Extended, APFS, FAT32, exFAT, read-only, and network volumes; supports live connect/eject/reconnect and saving onto FAT32/exFAT. |
| **Tiger `Classic.prefPane`** | Preference Pane | Works | Opens via Behistun Launcher's **Preference Panes** menu to manage System Folder selection, startup options, and desktop database rebuilds. |
| **Carbon dual-mode apps** (e.g., AppleWorks 6, Office 2004) | Carbon CFM | Works | Open in the Mac OS X PowerPC subsystem by default, or in Classic via **Open in Classic** / **Always Open in Classic** in Behistun Launcher (or automatically on Classic-only installs). |

---

## Utilities, Internet & Developer Tools

| Application / Category | Type | Status | Notes |
|---|---|---|---|
| **Internet Explorer 5.2** | Carbon CFM | Works | Browsing HTTP/retro sites (e.g., FrogFind), local files, window snapping, and Finder/`open` URL handling work. Modern HTTPS/TLS sites are limited by IE 5.2's own engine. |
| **Transmission 2.22** | Cocoa | Works | Preferences, port check, and Create Torrent File work. |
| **Hex Fiend** | Cocoa | Works | Editing, printing, and **PDF › Save as PDF** work. |
| **Mactracker 5.3** | Carbon (REALbasic) | Works | Model browsing, network update checks, and QuickTime Startup/Death Chimes work. |
| **The Unarchiver 3.2** (PPC slice) | Cocoa | Works | Extracts `.sit`, `.bin`, and other classic archives cleanly. |
| **StuffIt Standard 7.0.3** (Expander, DropStuff/Zip/Tar) | Carbon CFM | Works | Installer runs as root; Expander and Drop tools handle drag-and-drop and `open -a`. |
| **xACT** | Cocoa | Works | Audio conversion UI and workflows work. |
| **Mini vMac** (PPC build) | Carbon | Works | Boots System 7.5.3 with responsive mouse/keyboard. In VMs without hardware OpenGL, launch with `PPCX_GL=host` if the screen stays black. |
| **Wireshark 1.9.2** (`tshark`, `capinfos`, `editcap`, `mergecap`) | X11 (GTK) | Works (no live capture) | Auto-starts XQuartz when needed; opens and decodes `.pcap` captures with packet list, protocol tree, hex view, and display filters. Live capture requires `/dev/bpf*` access and a PowerPC capture helper. |
| **MSN Messenger 4.0** | Carbon | Works (no service) | Setup Assistant, RTF save, and printing work; the .NET Messenger service itself is shut down. |
| **Xcode 3.1.4** (optional, in Behistun Setup) | Cocoa (GC) | Works | In both Mac OS X subsystems: creating, building, running and debugging a project, Interface Builder, and the compilers (gcc 4.0, gcc 4.2, LLVM gcc 4.2) for 32-bit and 64-bit PowerPC and Intel. The debugger cannot attach to a program that is already running. Projects that build with Ant need the 64-bit subsystem. |
| **Icon Composer (Xcode 3)** | Cocoa (GC) | Works | Opens and shows icons, in both Mac OS X subsystems. |
| **Shark, Reggie SE, BigTop & Saturn (Xcode 3)** | Cocoa | Opens | In both Mac OS X subsystems (the 32-bit one needs Behistun 1.2.2, with Xcode installed by its Setup). BigTop and Saturn open without a window. Measuring a program was not tried. |
| **Build Applet (Xcode 3)** | Python script | Does not run | Not in Behistun Launcher's list for that reason. |
| **PowerPC Screen Savers** | ScreenSaver bundle | Works | Install via Behistun Launcher or `tools/install_saver.py` (see [SAVERS_WIDGETS.md](SAVERS_WIDGETS.md)). |
| **PowerPC Preference Panes** | PrefPane bundle | Works | Run via Behistun Launcher's **Preference Panes** menu (see [PREFERENCE_PANES.md](PREFERENCE_PANES.md)). |
| **Installer Packages (`.pkg` / `.mpkg`)** | Installer | Works | PowerPC preflight/postflight scripts are wrapped automatically by Behistun Launcher's installer shim (`tools/ppc_pkg_install.sh`). |

---

## PowerPC Java

PowerPC Java is an optional add-on installed via Behistun Setup (`import/java`) from Apple's Java updates or a Mac OS X 10.4/10.5 system:

- **Tested runtimes:** Java `1.3.1_16`, `1.4.2_16`, `1.4.2_21`, and `1.5.0_19` (Tiger/Snow Leopard updates).
- **What works:**
  - `java`, `javac`, multithreading, garbage collection, and standard libraries run reliably on Java 1.4.2 and 5.0.
  - Java 5 runs in compiled **mixed mode** (HotSpot client JIT), with JVM safepoint polls and implicit `NullPointerException` / `ArithmeticException` Mach exception handling working.
  - Swing and AWT windows render with Aqua appearance and handle buttons, text fields, and multi-script keyboard input.
- **Known Java limitations:**
  - Java `1.3.1` garbage collection can stall under heavy multi-threaded allocation.
  - Leopard's Java 5 builds (`1.5.0_13`, `1.5.0_30`) can crash in the garbage collector under load on Behistun Subsystem for 32-bit PowerPC Mac OS X. On the 64-bit subsystem, which they were built for, `1.5.0_30` runs (alongside 1.3.1 and 1.4.2).

---

## Desktop & System Integration

- **Windowing & Dock:** Mission Control, Spaces, native drop shadows, left/right/full-screen window snapping, live unsnap sizing, Dock minimize/unminimize (Cocoa and Carbon), Dock right-click window switching, Dock file drops, Hide/Unhide (`Cmd+H`), and multi-display menu bars.
- **Input & Internationalization:** Multi-script keyboard support across Cocoa, Carbon, Java, X11, and Classic apps (including Hebrew, Arabic, Greek, Russian, Ukrainian, Georgian, Japanese, Simplified & Traditional Chinese, Korean, and European layouts), dead-key accent composition, custom QuickDraw cursors, and global Carbon hot keys.
- **Media, Printing & Networking:** Modern HTTPS (TLS 1.2/1.3) for `SecureTransport` and OpenSSL 0.9.8 clients, Photos/Music/Movies Media Browser bridge (with on-demand HEIC/HEVC export), CoreAudio & Sound Manager playback/recording, CoreMIDI, QuickTime camera capture (AVFoundation), Speech Synthesis & Recognition, optical DVD burners (`SCSITaskLib`), ColorSync display profiles, printing & **Save as PDF**, and Help books opened in your default browser.
- **Devices:** programs find and use USB devices through IOKit, force feedback wheels and sticks through this Mac's own framework, and cameras and phones through Image Capture. Scanners work with their own software (TWAIN) where it talks to the scanner over USB.
- **Memory of 64-bit programs:** a 64-bit program in Behistun Subsystem for 64-bit PowerPC Mac OS X can address up to about 250 GB (actual usage is limited by the Mac's memory and swap), and is told how much memory the Mac has, up to 32 GB. Its code, and small initial allocations, stay below 4 GB. 32-bit programs have 4 GB of address space and are told 2 GB, in either subsystem.
- **Universal (`ppc` + `i386`) apps:** Older 32-bit Universal apps can be patched and run via their PowerPC slice in Behistun Launcher.

---

## Known Limitations

- **Blank online welcome screens:** iWork '09 and iWeb welcome windows are blank because their original Apple web endpoints no longer exist.
- **First document open time in iWork '09:** Opening the first new document in Pages, Keynote, or Numbers takes ~10–20 seconds while frameworks initialize.
- **Quick Look in Open dialogs:** Uses modern macOS Quick Look thumbnails; Snow Leopard's Intel-only `quicklookd` live preview generators are not available.
- **Retina / HiDPI scaling:** Windows default to 1× scaling unless **Sharp Text on Retina Displays** (`PPCX_HIDPI`) is enabled in Behistun Launcher. With HiDPI enabled, Quartz drawing (Cocoa apps, title bars) is crisp while legacy QuickDraw drawing (some Carbon dialogs) remains pixel-doubled.
- **Character Viewer (`Edit › Special Characters`):** Not available inside PowerPC apps (use macOS keyboard layouts/IMEs directly).
- **Classic window & display limits:** Classic supports up to ~56 simultaneous Mac OS 9 windows, up to 3,840 px display width, and detects newly connected displays after restarting Classic.
- **Kernel extensions & hardware dongles:** Apps that depend on PowerPC kernel extensions (e.g., Logic Platinum's XSKey dongle or ScreenFlow's `VaraAudio`) cannot load those drivers on modern macOS.
