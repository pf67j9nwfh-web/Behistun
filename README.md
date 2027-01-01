<p align="center">
  <img src="docs/images/behistun-icon.png" width="128" height="128" alt="Behistun icon">
</p>

<h1 align="center">Behistun</h1>

<p align="center">
  <b>Run PowerPC Mac OS X and Classic Mac OS software natively on Apple Silicon Macs</b>
</p>

<p align="center">
  <a href="#installing">Installation</a> ·
  <a href="#tested-software">Tested Software</a> ·
  <a href="#running-it">Running It</a> ·
  <a href="docs/CLASSIC.md">Classic (Mac OS 9)</a> ·
  <a href="#how-it-functions">How It Functions</a> ·
  <a href="docs/COMPATIBILITY.md">Compatibility</a> ·
  <a href="RELEASE_NOTES.md">Release Notes</a>
</p>

<p align="center">
  <img src="docs/images/screenshot-photoshop.jpg" alt="Adobe Photoshop CS2 running on macOS 27 next to Behistun Launcher">
  <br><sub>Adobe Photoshop CS2 (PowerPC, 2005) on macOS 27.</sub>
</p>

---

Behistun is a compatibility layer and translator for running deprecated and discontinued Mac OS, Mac OS X, OS X, and macOS applications on modern Apple Silicon Macs. While Apple has routinely deprecated and removed many frameworks over the years (68k, PowerPC, Intel), Behistun seeks to restore much of this lost functionality and allow you to continue to use software you love directly within the modern macOS environment. Since a lot of software has fallen victim to price gouging, lost functionality, discontinuation, and indefinite subscription models, Behistun allows you to run these titles in a lightweight environment directly on your machine and fully integrated into your desktop rather than having to use virtual machines or emulators. This has the benefit of being much lighter-weight, easier to use, easier to integrate into multi-monitor setups, and able to directly use features such as 3D video acceleration. Behistun includes its own custom translator called **ppcx** (and **ppcx64** for 64-bit PowerPC), native arm64 programs that directly translate the 32-bit and 64-bit PowerPC code of the application running and the frameworks it relies upon. Behistun maps the application's calls to modern macOS and integrates it into the modern macOS window server, menu bar, Dock, clipboard, audio, peripherals, printing, Apple Events, and even provides hardware-accelerated OpenGL support through Metal translation.

*The name for this project comes from the Persian Behistun Inscription. The Behistun Inscription is widely regarded as the equivalent of the Rosetta Stone for deciphering cuneiform writing.*

Behistun plans to support four different subsystem components for running applications:

| Name                                           | Implementation Status | Dependencies                                                                                                     | Runs                                                                                                                    | Supported Software Release Date Range (approximate) |
| ---------------------------------------------- | --------------------- | ---------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------- |
| Behistun Subsystem for 32-bit PowerPC Mac OS X | **Done**              | Mac OS X 10.6 Snow Leopard Installation Disc Image                                                               | 32-bit PowerPC Mac OS X programs, Universal binary programs with a 32-bit PowerPC slice, PowerPC Carbon-based programs. | 2000–2010                                           |
| Behistun Subsystem for Classic                 | **Done**              | Mac OS X 10.4 Tiger (PowerPC) DVD or 4-CD Set, Mac OS 9 Classic Environment Installation Package / System Folder | PowerPC and 68k Classic Mac OS applications, PowerPC Carbon-based programs.                                             | 1984–2002                                           |
| Behistun Subsystem for 64-bit PowerPC Mac OS X | **Done**              | Mac OS X 10.5 Leopard Installation Disc Image                                                                    | 32- and 64-bit PowerPC Mac OS X programs, Universal binary programs with 32-bit and/or 64-bit PowerPC slices, PowerPC Carbon-based programs. | 2005–2010 (64-bit), 2000–2010 (32-bit)              |
| Behistun Subsystem for 32-bit Intel macOS      | Exploration           | macOS Mojave Installer App                                                                                       | 32-bit Intel Mac OS X / macOS programs, Universal binary programs with a 32-bit Intel slice.                            | 2006–2019                                           |

These subsystems are all independent of each other, so you only need to install whichever ones are required for your particular use case. Applications that support running under multiple subsystems (Fat Binary / Universal, Carbon) can be launched on whichever one you prefer if you have multiple installed, defaulting to the newest one. A fifth subsystem for running 64-bit Intel applications may eventually be in the works once macOS 28 comes out.

**Which PowerPC Mac OS X subsystem should I install?** The 64-bit subsystem, based on Leopard, runs both 32-bit and 64-bit PowerPC applications, so you do not need both. The original 32-bit only subsystem, based on Snow Leopard, has been kept so existing users don't have to redo their setups, and because some apps may benefit from Snow Leopard's newer libraries. You can install either one individually or both side by side. Each only needs its own version of Mac OS X: Leopard for the 64-bit subsystem, Snow Leopard for the 32-bit one (which uses Leopard only for the optional iDVD support).

While Behistun seeks to emulate the experience of running Rosetta 1.0 on Mac OS X Snow Leopard, neither Rosetta 1.0 nor 2.0 is relied upon for this project (although earlier proofs of concept did directly use them). Behistun does rely on some dependencies from earlier versions of Mac OS, Mac OS X, and macOS depending on which subsystems you choose to run. Behistun extracts the needed library files from those earlier OS releases and uses them to run the software on modern macOS. These dependencies help ensure the viability of this project and keep its scope manageable (at least for now). While applications may appear to be running in a virtual machine coherence-like mode (excluding Behistun Subsystem for Classic, which runs Apple's Classic Environment via Tiger's TruBlueEnvironment), this is due to Behistun using these older libraries to draw the graphics of the programs — the programs themselves are running directly under modern macOS.

> **No Apple software is included.** **Behistun Setup** guides you through the gathering process and makes it easy to extract any files needed from the dependencies of the subsystem you're installing. This repository and the installer package hold only this project's own code, lists of the files to use (names and checksums), and small patches containing only the bytes this project changes.

## Requirements

| | |
|---|---|
| **Mac** | Apple Silicon Mac running macOS 27 Golden Gate (possibly compatible with macOS 11 through 26, but untested) |
| **Disk** | **32-bit PowerPC Mac OS X subsystem:** about 4 GB for Behistun, plus about 12 GB free while Setup works.<br>**64-bit PowerPC Mac OS X subsystem:** about 4 GB for Leopard's files, plus about 10 GB free while Setup works.<br>**Classic subsystem:** about 3 GB (~900 MB for Tiger's files plus your Mac OS 9 disk image). |
| **Snow Leopard** *(for 32-bit PowerPC)* | A **Mac OS X 10.6 Snow Leopard install disc image** (`.iso` or `.dmg`). The retail 10.6.3 DVD is archived at the Internet Archive: [691-6634-A, Mac OS X Snow Leopard Install DVD 10.6.3](https://archive.org/details/691-6634-A2ZMac_OS_Snow_Leopard._Install_DVD._v10.6.3_DVD_DL) — Setup links to it. Access to a Mac that runs Snow Leopard works too. |
| **Leopard** *(for 64-bit PowerPC)* | A **Mac OS X 10.5 Leopard install disc image** (`.iso` or `.dmg`) or an export made with the **Leopard Export Kit** from a Mac running Leopard, plus Apple's 10.5.8 updates (Setup links to the disc and downloads the updates). |
| **Tiger & Mac OS 9** *(for Classic)* | A **Mac OS X 10.4 Tiger (PowerPC)** install DVD or 4-CD set ([Mac OS X 10.4 Tiger Retail DVD on Internet Archive](https://archive.org/details/macosx10.4tigerretaildvd) — Setup links to it) and a **Mac OS 9 System Folder** or installer package ([Mac OS 9 Install Disc on Internet Archive](https://archive.org/details/macos9installdisc) — Setup links to it). Snow Leopard is **not** required if you only want Classic. |
| **Internet** | For Apple's Snow Leopard or Leopard updates and, optionally, PowerPC Java — or copies you already have. |

**Intel Macs running macOS 11 through macOS 26 are unsupported due to the custom ppcx translator being written for Arm. Please see the Rosettus for Catalina or Rosettus for Mojave projects as an untested potential solution. Support may be considered in the future.**

## Installing

1. **Open `Behistun.pkg`.** It installs **Behistun Launcher** in Applications (along with **Behistun Subsystem for Classic**) and opens **Behistun Setup**.

2. **Choose your subsystem(s) and follow Setup.** You can install **Behistun Subsystem for 32-bit PowerPC Mac OS X**, **Behistun Subsystem for 64-bit PowerPC Mac OS X**, **Behistun Subsystem for Classic**, or any combination — each works independently, and Setup will ask at the end if you want to set up additional subsystems.

   **Behistun Subsystem for 32-bit PowerPC Mac OS X (Snow Leopard) / 64-bit PowerPC Mac OS X (Leopard):**

   | Step | Action |
   |---|---|
   | **Install Disc / Export** | Identify and provide your Snow Leopard (32-bit) or Leopard (64-bit) installation disc image or Export Kit archive. |
   | **Updates** | Identifies and helps you download Apple's 10.6.8 or 10.5.8 update packages if needed. |
   | **PowerPC Java** *(optional)* | Only needed for apps that require PowerPC Java. |
   | **iDVD Support** *(optional, 32-bit only)* | Only for iDVD. Provide a Mac OS X 10.5 Leopard install disc image or source file export and Setup extracts the PowerPC version of ProKit, a framework iDVD needs (not included with Snow Leopard). |
   | **Xcode 3.1.4** *(optional)* | Provide the Xcode 3.1.4 disk image to install Xcode, Interface Builder, and the PowerPC/Intel compilers inside the subsystem (command-line tools run via `/Library/Behistun/behistun-dev`). |

   **Behistun Subsystem for Classic (Mac OS 9):**

   | Step | Action |
   |---|---|
   | **Tiger** | Provide a PowerPC Mac OS X 10.4 Tiger installation DVD, Disc 1 (and Disc 2 for non-English languages) of the 4-CD set, a Tiger disk, or a Tiger Export Kit archive. |
   | **Mac OS 9** | Provide a Mac OS 9 installer package (or `.zip` / disc image), or point Setup at an existing Mac OS 9 System Folder. |
   | **Install** | Choose the disk image size for Mac OS 9 and click **Install**. Setup extracts Tiger's Classic files (~900 MB) and creates your Mac OS 9 disk image. |

   Then click **Install**. macOS asks for your administrator password once; Setup unpacks the files and installs them for every user of this Mac (Snow Leopard takes **5–30 minutes**; Classic takes a few minutes), and you can keep using your Mac meanwhile. Apple's downloads stay in **Behistun Downloads** in your home folder, so they are only fetched once.

3. **Find your apps.** In Behistun Launcher click **Search This Mac**, then optionally hit **Patch All…**. Both PowerPC Mac OS X apps and Classic Mac OS apps are detected automatically (with their original icons), and from then on they open like normal modern macOS applications or can be launched using the Launcher.

<p align="center">
  <img src="docs/images/screenshot-setup-updates.jpg" width="49%" alt="Behistun Setup: Snow Leopard Updates">
  <img src="docs/images/screenshot-setup.jpg" width="49%" alt="Behistun Setup: Welcome">
</p>

**Have a Mac that still runs Snow Leopard, Leopard, or Tiger?**
- For **Snow Leopard**, copy the *Snow Leopard Export Kit* from **Library › Behistun › Export Kits › Snow Leopard Export Kit** to that Mac and double-click **Export from Snow Leopard.command**. Choose the `Behistun-SL-export.tar.gz` it creates on Setup's Snow Leopard page (no updates needed).
- For **Leopard**, copy the *Leopard Export Kit* from **Library › Behistun › Export Kits › Leopard Export Kit** to that Mac and double-click **Export for 64-Bit PowerPC.command**. Choose the `Behistun-Leopard-export.tar.gz` it creates on Setup's Leopard page.
- For **Tiger**, click **Show Tiger Export Kit** on Classic Setup's Tiger page, copy it to your PowerPC Tiger Mac, and double-click **Export from Tiger.command** to create `Classic Tiger Export.cpgz`.

Setup can be opened again at any time from Behistun Launcher's **File › Behistun Setup…**, and **File › Uninstall Behistun…** removes everything (or individual subsystems) while leaving your documents and downloads untouched.

## Tested Software

<p align="center">
  <img src="docs/images/screenshot-word2004.jpg" width="49%" alt="Microsoft Word 2004 on macOS 27">
  <img src="docs/images/screenshot-appleworks.jpg" width="49%" alt="AppleWorks 6 on macOS 27">
  <br><sub>Microsoft Word 2004 and AppleWorks 6 from 2004 and 2000, on macOS 27.</sub>
</p>

<p align="center">
  <img src="docs/images/screenshot-classic.png" width="80%" alt="Behistun Subsystem for Classic running Mac OS 9 apps on macOS 27">
  <br><sub>Behistun Subsystem for Classic running Mac OS 9 applications directly alongside modern macOS windows.</sub>
</p>

While Behistun aims to be as seamless and functional as Rosetta 1.0 was on Mac OS X Snow Leopard, it is more similar to running Windows applications under Wine than it is to Rosetta in terms of stability and compatibility. Many applications have been used for testing, but gaps will still remain and everything may not function perfectly even on tested applications. macOS has removed **a lot** of kernel functions, frameworks, and libraries over the years, and many items are not remapped or patched until encountered during testing. The tightened security of modern macOS can also sometimes cause problems. Some of the applications tested have more modern ports available, but they have been included for greater coverage of potential shortcomings. All testing has been performed on an M1 Max, and application performance tends to be much better than it was on bare-metal Intel Macs running Mac OS X Snow Leopard. Newer M-series chips should function even better given most software of this era is heavily dependent on single-core performance and the M1 series chips have the lowest single-core performance of all M-series chips (and even the A18 Pro in the case of the MacBook Neo).

Confirmed working, among others (for applications that have more modern ports, this refers to the PowerPC / Classic version):

| Productivity | Creative | Games & Classic Mac OS |
|---|---|---|
| Microsoft Office 2004 and 2008 (Word, Excel, PowerPoint, Entourage) | Adobe Photoshop, Illustrator, InDesign, and GoLive CS2 (copies without Adobe's activation), Photoshop and Illustrator CS4 | SimCity 4, Halo, Zoo Tycoon 2, Colin McRae Rally Mac, Build-a-lot |
| AppleWorks 6 | Macromedia FreeHand MX, Blender 2.63 | Kid Pix Deluxe 4, Minecraft 1.2.5 (PowerPC Java) |
| iWork '09 (Keynote, Pages, Numbers) | iDVD, Adobe Version Cue CS2, Vue 5 Esprit | Classic Mac OS: SimpleText, Graphing Calculator, Sherlock 2, Internet Explorer 5, Nanosaur |
| TextWrangler, Hex Fiend, Xcode 3.1.4 | | Internet Explorer 5.2, Mactracker, Transmission, Wireshark |

PowerPC Java 1.3.1, 1.4.2 and 5, PowerPC screen savers, preference panes, command-line tools, and Mac OS 9 (68k & PowerPC) Classic applications work as well. The full list, with what was tested in each app and known issues, is in **[docs/COMPATIBILITY.md](docs/COMPATIBILITY.md)** (and Classic details in **[docs/CLASSIC.md](docs/CLASSIC.md)**).

Custom-made programs have also been used in testing to try to cover potential known gaps.

## Running It

<p align="center">
  <img src="docs/images/screenshot-launcher.png" width="80%" alt="Behistun Launcher">
</p>

**Behistun Launcher** lists the PowerPC Mac OS X and Classic Mac OS programs on your Mac (including their original icons).

* **Open** runs the selected app.
* **Patch** changes the app so it launches in the normal manner without having to use Behistun Launcher.
* **Unpatch** unpatches the app so it's restored to its original state.
* **File › Patch New PowerPC Apps Automatically** automatically patches new PowerPC apps as they appear.
* **Drop an app on the Launcher's icon**, in the Dock or in Finder, to open it — works for both PowerPC Mac OS X apps and Mac OS 9 apps.
* **Make Launcher** leaves the app untouched and makes a separate launcher in `~/Applications/Behistun` instead (for apps on read-only disks or single-file Classic apps, for example).
* **App Settings…** (⌘E) has compatibility switches that can be enabled on a case-by-case basis (including **Always open in Classic** for Carbon apps that run in both Mac OS X and Mac OS 9).
* **Settings for All Apps…** has compatibility switches that automatically apply to all apps.
* **Mount Disc Image…** mounts a game's or installer's disc image, opens it in Finder, and reports it to the app as an actual physical disc drive (for apps that check).
* **Run Installer…** runs a PowerPC installer once without adding it to the list.
* **9 (Classic) toolbar button** opens **Behistun Subsystem for Classic** to start/stop Classic, open a Mac OS 9 Finder window, switch color depth or 3D graphics mode, or resize the Mac OS 9 disk image. What Mac OS 9 can connect to is chosen in **Settings for All Apps…**.

Every command has a keyboard shortcut:

| Command | Shortcut | | Command | Shortcut |
|---|---|---|---|---|
| Add… | ⌘O | | Search This Mac | ⌘F |
| Open (the selected app) | ⌘↓ | | Patch All… | ⇧⌘P |
| Show in Finder | ⇧⌘R | | Preference Panes… | ⌥⌘P |
| Rescan | ⌘R | | Patch New PowerPC Apps Automatically | ⌥⌘A |
| Run Installer… | ⌘I | | Behistun Setup… | ⇧⌘S |
| Mount Disc Image… | ⇧⌘M | | Uninstall Behistun… | ⌥⇧⌘U |
| Remove from List | ⌘⌫ | | List Universal Apps | ⇧⌘U |
| Show Removed Items | ⇧⌘⌫ | | Sharp Text on Retina Displays | ⇧⌘T |
| App Settings… | ⌘E | | About Behistun Launcher | ⇧⌘A |
| Settings for All Apps… | ⌥⌘E (or ⌘,) | | Hide / Hide Others / Show All | ⌘H / ⌥⌘H / ⌥⇧⌘H |
| Close | ⌘W | | Minimize / Zoom / Bring All to Front | ⌘M / ⌃⌘Z / ⌃⌘F |

The launched PowerPC or Classic app runs in the modern userspace of macOS and integrates directly with your desktop, Mission Control, Show Desktop, Dock, clipboard, audio, and printing.

More features:

* **Classic Mac OS (Mac OS 9) Environment** via **Behistun Subsystem for Classic** — runs 68k and PowerPC Classic apps side by side with modern macOS windows, with per-app Dock icons, shared clipboard, printing to PDF, color depth switching, 3D graphics (QuickDraw 3D / RAVE / OpenGL via Metal), optional network isolation, and no Snow Leopard required ([docs/CLASSIC.md](docs/CLASSIC.md)).

<p align="center">
  <img src="docs/images/screenshot-classicconfig.png" width="48%" alt="Behistun Subsystem for Classic window">
  <br><sub>Behistun Subsystem for Classic: start/stop Classic, open a Mac OS 9 Finder window, switch color depth or 3D graphics mode, and manage Mac OS 9 settings.</sub>
</p>
* **PowerPC screen savers** run full screen and in the System Settings preview ([docs/SAVERS_WIDGETS.md](docs/SAVERS_WIDGETS.md)).
* **Old "Mac OS Standard" (HFS) disc images** — older CD images such as AppleWorks 6 are automatically converted to HFS+ when mounted from Behistun Launcher since HFS support was dropped in macOS Catalina ([docs/HFS_DISCS.md](docs/HFS_DISCS.md)).
* **PowerPC Preference Panes** open from **File › Preference Panes…** — Adobe Version Cue CS2's and Tiger's Classic pane, for example ([docs/PREFERENCE_PANES.md](docs/PREFERENCE_PANES.md), [docs/VERSION_CUE.md](docs/VERSION_CUE.md)).
* **Support for full-screen games**.
* **Sharp text on Retina displays** *(experimental)*: **File › Sharp Text on Retina Displays** draws PowerPC windows at 2x. What apps draw with Quartz is drawn at 2x; QuickDraw drawing stays at 1x.
* **Menu bar apps**: a PowerPC app's menu bar items (`NSStatusItem`), text or icon, show in macOS's menu bar. Menu-bar-only (agent) apps and apps that switch between the two are supported.

Every run writes a log you can open with **Show Log** (in `~/Library/Logs/Behistun`, and `~/Library/Logs/Classic.log` for Classic); macOS puts crash reports in `~/Library/Logs/DiagnosticReports`. Common problems and their fixes: [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

Dashboard widgets are also supported through Behistun Panel. Behistun Panel is an overlay or window that emulates the look and functionality of the classic Mac OS X Dashboard and allows you to run widgets on it. Please note that most Dashboard widgets rely upon ancient versions of HTML, CSS, JS, and potentially dead backend servers. Compatibility and functionality of widgets is extremely mixed.

<p align="center">
  <img src="docs/images/screenshot-behistun-panel.png" width="80%" alt="Behistun Panel">
</p>

## How It Functions

* **ppcx / ppcx64** (`translator/`) map a 32-bit or 64-bit PowerPC address space into a native process, load Snow Leopard's, Leopard's, or Tiger's PowerPC dyld, frameworks, and the app into it, and run them with an interpreter and a JIT to arm64, with G4/G5 semantics: AltiVec, fused multiply-add, and the PowerPC commpage.
* They stand in for the Mac OS X 10.6 / 10.5 / 10.4 kernel: PowerPC system calls, Mach traps and messages, threads, signals, and exceptions are carried out by this Mac or by ppcx/ppcx64 itself.
* Where the 10.6 / 10.5 / 10.4 frameworks cannot talk to today's services, ppcx/ppcx64 answer those framework calls with this Mac's own frameworks: window backing stores (with `NSWindow` integration for Mission Control and Show Desktop), native macOS menus, the pasteboard, Core Audio and CoreMIDI, Apple Events, modern TLS, and printing. OpenGL uses host hardware OpenGL when available, with automatic fallback through gl4es and ANGLE to Metal.
* **Behistun Subsystem for Classic** (`classic/`) runs Apple's Tiger `TruBlueEnvironment` under `ppcx` with shims for framebuffer compositing, Control Strip, drag outlines, Mac OS 9 Dock proxies, printing to PDF, and optional user-space TCP/IP networking with modern TLS.
* Services macOS no longer provides in a form 10.6, 10.5, or 10.4 understands (pasteboard, font server, coreservicesd) run as translated daemons, started on demand by launch agents named `com.behistun.ppc.*`, `com.behistun.leopard.*`, and `com.behistun.classic.*`.

More: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## For Developers and Power Users

<details>
<summary><b>Command-line PowerPC tools</b></summary>

PowerPC command-line programs run through the `behistun` command (typed directly, macOS refuses them with *Bad CPU type in executable*):

```sh
/Library/Behistun/behistun /path/to/ppc-tool arg1 "arg 2"
some-command | /Library/Behistun/behistun /path/to/ppc-filter > out.txt
```

The tool gets its arguments, environment and current folder, standard input, output and error, and `behistun` exits with the tool's exit status, so it works in scripts and pipelines. To type just a tool's name, put `behistun` on your `PATH` (`sudo ln -s /Library/Behistun/behistun /usr/local/bin/behistun`) or wrap the tool in a two-line script:

```sh
#!/bin/sh
exec /Library/Behistun/behistun /path/to/ppc-tool "$@"
```

PowerPC Java runs with `/Library/Behistun/rjava`: `rjava -version`, `rjava -jar App.jar`, `rjava javac Hello.java`, or `rjava -j 1.4 …` for an older version.

Apps from Terminal:

```sh
/Library/Behistun/behistun /Applications/SomeApp.app
/Library/Behistun/rpython /Library/Behistun/behistun_patch.py [--unpatch] /Applications/SomeApp.app
```
</details>

<details>
<summary><b>Installing without the package</b></summary>

Everything Setup does can be done manually. `import/dvd/import_from_dvd.sh --dvd DISC.iso --updates FOLDER Behistun-SL-export.tar.gz` makes the Snow Leopard export from a disc image (the updates are listed, with sizes and Apple's URLs, in `import/dvd/updates.tsv`), and `sudo ./install.sh --system Behistun-SL-export.tar.gz` installs it for every user. Without administrator rights, `./install.sh EXPORT` installs into `~/Library/Behistun`. `install.sh --update` re-installs this repository's files into an existing install; `uninstall.sh` (`--system` for the shared install, `--only macosx` or `--only classic` for a single subsystem) removes it. PowerPC Java: `import/java/README.txt`.

`PPCX_*` and `OAH_*` environment variables switch individual fixes off or turn on tracing: [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md), [translator/README.md](translator/README.md).
</details>

<details>
<summary><b>Building from source</b></summary>

The prebuilt binaries in `bin/` are built from `src/`, `classic/`, and `translator/` with the Command Line Tools on macOS 27:

| Component | Command |
|---|---|
| `ppcx`, the translator | `translator/build.sh` |
| `Behistun Launcher.app`, with Behistun Setup | `src/launcher/build.sh` |
| `Behistun Subsystem for Classic.app` | `classic/build-app.sh` |
| `rlaunch`, `libppcexec.dylib`, savers, preference panes, Version Cue helpers | `src/*/build.sh` |
| the installer package | `tools/mkpkg.sh VERSION` → `dist/Behistun VERSION.pkg` |

`bin/SOURCES.sha1` records which sources each prebuilt file was built from. After copying a rebuilt file into `bin/`, run `tools/binstamp.sh --update NAME`; `tools/binstamp.sh --check` lists files whose sources changed since, and `tools/mkpkg.sh` refuses to build while any are listed.

To try Behistun Setup from a checkout without touching the installed copy, start the Launcher's executable with `BEHISTUN_SETUP_KIT=<this repository>` and `BEHISTUN_SETUP_TEST_ROOT=<an empty folder>`: Setup then installs into that folder, without a password.

Tests: `tests/difftest.sh` (PowerPC programs compared with Snow Leopard's own output), `tests/behave_all.sh` (GUI apps, through `tools/hostui`), and the probes in `tests/goldengate/`.
</details>

## Future Plans

The current future plans are to continue developing this into a more mature product if there's demand for it. As more applications are tested under it, more gaps will undoubtedly be found and need to be resolved. As Apple continues to update macOS, new issues and gaps will undoubtedly arise and need to be fixed too.

With the 32-bit and 64-bit PowerPC Mac OS X subsystems and the Classic subsystem now implemented, a 32-bit Intel subsystem is planned.

Further reverse engineering of the dependencies Behistun uses — to do things like potentially modify the UI they draw to make it look more current (as an option) or mod in full Retina support — is desired.

A long-term desire would be to completely reverse engineer all of the dependencies that Behistun's various subsystems rely upon and remove the need for them. This would allow for much greater flexibility in integrating these applications into the modern macOS user space, modding them, and easily porting Behistun onto other platforms. However, this would be a monumental task even with the assistance tools available today and would require a lot of work to ensure compatibility with everything. This project is already quite complex without this potential addition.

## Legal

Behistun is not affiliated with Apple. Mac OS, Mac OS X, OS X, macOS, and the frameworks and libraries Behistun uses are Apple's software. They are taken only from a copy that the end user provides for interoperability with PowerPC and Classic Mac OS software. Third-party apps shown in the screenshots belong to their owners. Mac OS X libraries and frameworks are only allowed to run on genuine Macs and not emulators or virtual machines operating under non-Apple hardware.

The OpenGL-on-Metal libraries in `bin/gl/arm64` are third-party: gl4es (MIT) and ANGLE (BSD 3-clause, from Electron's macOS release); their licenses and notices are in [third_party/README.md](third_party/README.md) and `bin/gl/NOTICES.txt`, which is installed next to them. Everything else in this repository is under the MIT License ([LICENSE](LICENSE)).
