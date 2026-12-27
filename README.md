<p align="center">
  <img src="docs/images/behistun-icon.png" width="128" height="128" alt="Behistun icon">
</p>

<h1 align="center">Behistun</h1>

<p align="center">
  <b>Behistun allows you to run PowerPC Mac OS X Software on macOS Golden Gate on Apple Silicon Macs</b>
</p>

<p align="center">
  <a href="#installing">Installation</a> ·
  <a href="#what-runs">Tested Software</a> ·
  <a href="#using-behistun">Running It</a> ·
  <a href="#how-it-works">How It Functions</a> ·
  <a href="docs/COMPATIBILITY.md">Compatibility</a> ·
  <a href="RELEASE_NOTES.md">Release Notes</a>
</p>

<p align="center">
  <img src="docs/images/screenshot-photoshop.jpg" alt="Adobe Photoshop CS2 running on macOS 27 next to Behistun Launcher">
  <br><sub>Adobe Photoshop CS2 (PowerPC, 2005) on macOS 27.</sub>
</p>

---

Behistun is a compatability layer and emulator for running depracted and discontinued Mac OS, Mac OS X, OS X, and macOS applications on modern Apple Silicon Macs.  While Apple has routinely deprecated and removed many frameworks over the years (68k, PowerPC, Intel), Behistun seeks to restore much of this lost functionality and allow you to continue to use software you love directly within the modern macOS environment.  Since a lot of software has fallen victim to price gauging, lost functionality, discontinuation, and indefinite subscription models; Behistun seeks to allow you to run these titles in a lightweight environment directly on your machine and fully integrated into the environment rather than having to use virtual machines or emulators.  This has the benefit of being much lighterweight, easier to use, easier to integrate into multi-monitor setups, and also has the benefit being able directly use features such as 3D video accerelation.  Behistun includes its own custom translator called **ppcx** that is a native arm64 program that directly
translates the 32-bit PowerPC code of the application running and the frameworks it relies upon.  Behistun will map all of the application's code to modern macOS and allow it to integrate into the modern macOS window server, menubar, Dock, clipboard, audio, peripherals, printing, Apple Events, and even provide hardware accerated OpenGL support through Metal translation.

*The name for this project comes from the Persian Behistun Inscription.  The Behistun Inscription is widely regarded as the equilavent of the Rosetta Stone for deciphering cuneiform writing.*

Behistun plans to support four different subsystem components for running applications:

| Name                                           | Implementation Status | Dependencies                                                                                        | Runs                                                                                                                   | Supported Software Release Date Range (approximate): |
| ---------------------------------------------- | --------------------- | --------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------- |
| Behistun Subsystem for 32-bit PowerPC Mac OS X | Done                  | Mac OS X Snow Leopard Installation Disc Image                                                       | 32-bit PowerPC Mac OS X program, Universal binary programs with a 32-bit PowerPC slice, PowerPC Carbon based programs. | 2000-2010                                            |
| Behistun Subsystem for Classic                 | In Progress           | Mac OS X Tiger (PowerPC) Installation Disc Image, Mac OS 9 Classic Environment Installation Package | PowerPC and 68k Classic Mac OS applications, PowerPC Carbon based programs.                                            | 1984-2002                                            |
| Behistun Subsystem for 64-bit PowerPC Mac OS X | To Do                 | Mac OS X Leopard Installation Disc Image                                                            | 64-bit PowerPC Mac OS X programs, Universal binary programs with a 64-bit PowerPC slice.                               | 2005-2010                                            |
| Behistun Subsystem for 32-bit Intel macOS      | Exploration           | macOS Mojave Installer App                                                                          | 32-bit Intel Mac OS X / macOS programs, Universal binary programs with a 32-bit Intel slice.                           | 2006-2020                                            |

These subsystems are all independent of each other and a user only needs to whatever is required for their particular use case.  Applications that support running under multi-subsystems (Fat Binary / Universal, Carbon), are able to be launched on whichever one you desire if you have multiple installed, but will default to the newest one.  A fifth subsystem for running 64-bit Intel applications may eventually be in the works once macOS 28 comes out.

While Behistun seeks to emulate the experience of running Rosetta 1.0 on Mac OS X Snow Leopard, neither Rosetta 1.0 or 2.0 is relied upon for this project (although earlier proof of concepts did directly use them).  Behistun does really some dependencies from earlier versions of Mac OS, Mac OS X, and macOS depending on what subsystems you would like to run.  Behistun will extract several library files from these early versions of this OS, and use them to help run the software on modern macOS.  These dependencies are to help ensure the viability of this project and keep the scope of it down (at least for now).  While applications may appear to be running directly within a virtual machine in a coherence like mode (excluding the Behistun Subsystem for Classic), this is due to Behistun using these older libraries to help draw the graphics of the programs you are running and these programs are running directly under modern macOS.

> **No Apple software is included.**  **Behistun Setup** will guide you through the gathering process and make it easy to extract any files needed from any dependencies of the subsystem you're installing. This repository and the installer package hold only this project's own code, lists of the files to use (names and checksums), and small patches containing only the bytes this project changes.

## Requirements

| | |
|---|---|
| **Mac** | Apple Silicon Mac running macOS 27 Golden Gate (possibly compatible with macOS 11 through 26, but untested) |
| **Disk** | about 4 GB for Behistun, plus about 12 GB free while Setup works |
| **Snow Leopard** | a **Mac OS X 10.6 Snow Leopard install disc image** (`.iso` or `.dmg`). The retail 10.6.3 DVD is kept at the Internet Archive: [691-6634-A, Mac OS X Snow Leopard Install DVD 10.6.3](https://archive.org/details/691-6634-A2ZMac_OS_Snow_Leopard._Install_DVD._v10.6.3_DVD_DL) – Setup links to it. Access to a Mac that runs Snow Leopard works too. |
| **Internet** | for Apple's Snow Leopard updates (1.6 GB) and, optionally, PowerPC Java (130 MB) – or copies you already have |

**Intel Macs running macOS 11 through macOS 26 are unsupported due to the custom ppcx translator being written for Arm. Please see the Rosettus for Catalina or Rosettus for Mojave projects as an untested potential solution.  Support may be considered in the future.**

## Installing

1. **Open `Behistun.pkg`.**. It installs **Behistun Launcher** in
   Applications and opens **Behistun Setup**.

2. **Follow Behistun Setup.**

   | Step | Action |
   |---|---|
   | **Snow Leopard** | Identify and provide your Snow Leopard installation disc or source file export. |
   | **Snow Leopard Updates** | Identifies and helps you download the Snow Leopard update packages if needed. |
   | **PowerPC Java** *(optional)* | Only needed for apps that require PPC Java. |
   | **iDVD Support** *(optional)* | Only for iDVD. Provide an Mac OS X 10.5 Leopard install disc image or source file export and Setup takes the PowerPC version of ProKit, a framework iDVD needs, from it. This package isn't include with Snow Leopard. |

   Then click **Install**. macOS asks for your administrator password once; Setup unpacks
   Snow Leopard from the disc, brings it up to 10.6.8 with the updates and installs it for every
   user of this Mac. It takes **5–30 minutes**, and you can keep using your Mac meanwhile.
   Apple's downloads stay in **Behistun Downloads** in your home folder, so they are only fetched
   once.

3. **Find your apps.** In Behistun Launcher click **Search This Mac**, then optionally hit **Patch All…**. From then
   on your PowerPC apps open like normal modern macOS applications or can be launched using the launcher.

<p align="center">
  <img src="docs/images/screenshot-setup-updates.jpg" width="49%" alt="Behistun Setup: Snow Leopard Updates">
  <img src="docs/images/screenshot-setup.jpg" width="49%" alt="Behistun Setup: Welcome">
</p>

**Have a Mac that still runs Snow Leopard?** Instead of a disc image, copy the *Snow Leopard Export
Kit* from **Library › Behistun › Export Kits › Snow Leopard Export Kit** to that Mac and double-click **Export from Snow
Leopard.command** there. Choose the `Behistun-SL-export.tar.gz` it makes on Setup's Snow Leopard page;
no updates are needed then.

Setup can be opened again at any time from Behistun Launcher's **File › Behistun Setup…**, and
**File › Uninstall Behistun…** removes everything again (your documents and downloads stay).

## Tested Software

<p align="center">
  <img src="docs/images/screenshot-word2004.jpg" width="49%" alt="Microsoft Word 2004 on macOS 27">
  <img src="docs/images/screenshot-appleworks.jpg" width="49%" alt="AppleWorks 6 on macOS 27">
  <br><sub>Microsoft Word 2004 and AppleWorks 6 from 2004 and 2000, on macOS 27.</sub>
</p>

While Behistun aims to be as seemless and as functional as Rosetta 1.0 was on Mac OS X Snow Leopard, it is more similar to running Windows applications under Wine than it is to Rosetta in terms of stability and compatibility.  Many applications have been used for testing but gaps will still remain and everything still may not function perfectly even on tested applications.  macOS has removed **a lot** of kernel functions, frameworks, and libraries over the years and many items have not been appropriately remapped or patched until it comes across during testing.  The tightened security of modern macOS can also sometimes cause problems.  Some of the applications tested have more modern ports that are available, but they have been included for greater coverage of potential shortcomings.  All testing has been performed on a M1 Max and application performance tends to be much better than it was on bare metal Intel Macs running Mac OS X Snow Leopard. Newer M-series chips should function even better given most of the software of this era is heavily dependent on single core performance and the M1 series chips have the worst single core performance of all M-series chips (and even the A18 Pro in the case of the MacBook Neo).

Confirmed working, among others (For any applications that have more modern ports, this refers to the PPC version):

| Productivity | Creative | Games and more |
|---|---|---|
| Microsoft Office 2004 (Word, Excel, PowerPoint, Entourage) | Adobe Photoshop, Illustrator, InDesign and GoLive CS2 | SimCity 4, Halo, Zoo Tycoon 2, Build-a-lot |
| AppleWorks 6 | Blender 2.63 | Kid Pix Deluxe 4 |
| iWork '09 (Keynote, Pages, Numbers) | Adobe Version Cue CS2 | Internet Explorer 5.2, Mactracker |
| TextWrangler, Hex Fiend | | Transmission, Wireshark |

PowerPC Java 1.3.1, 1.4.2 and 5, PowerPC screen savers, preference panes, and command-line tools work as well. The full list, with what was tested in each app and the known issues, is in **[docs/COMPATIBILITY.md](docs/COMPATIBILITY.md)**.

Custom made programs have also been used in testing to try to cover any potential known gaps.

## Running It

<p align="center">
  <img src="docs/images/screenshot-launcher.png" width="80%" alt="Behistun Launcher">
</p>

**Behistun Launcher** lists the PowerPC programs on your Mac.

* **Open** runs it.
* **Patch** changes the app so it launches in the normal manner without having to use the Behistun Launcher.
* **Unpatch** unpatches the app so it's restored to its original state.
* **File › Patch New PowerPC Apps Automatically** automatically patches new PowerPC apps as they appear.
* **Make Launcher** leaves the app untouched and makes a separate launcher in
  `~/Applications/Behistun` instead (for apps on read-only disks, for example).
* **App Settings…** (⌘E) has compatibility switches that be enabled on a case by case basis.
* **Settings for All Apps…** compatibility switches that will automatically apply to all apps.
* **Mount Disc Image…** mounts a game's or installer's disc image reports it to the app as an
actual physical disc drive (for apps that check that).
* **Run Installer…** runs a PowerPC installer once without adding it to the list.

Every command has a keyboard shortcut:

| Command | Shortcut | | Command | Shortcut |
|---|---|---|---|---|
| Add… | ⌘O | | Search This Mac | ⌘F |
| Open (the selected app) | ⌘↓ | | Patch All… | ⇧⌘P |
| Show in Finder | ⇧⌘R | | Preference Panes… | ⌥⌘P |
| Rescan | ⌘R | | Patch New PowerPC Apps Automatically | ⌥⌘A |
| Run Installer… | ⌘I | | Behistun Setup… | ⇧⌘S |
| Mount Disc Image… | ⇧⌘M | | Uninstall Behistun… | ⌥⇧⌘U |
| Remove from List | ⌘⌫ | | List 32-Bit Universal Apps | ⇧⌘U |
| Show Removed Items | ⇧⌘⌫ | | Sharp Text on Retina Displays | ⇧⌘T |
| App Settings… | ⌘E | | About Behistun Launcher | ⇧⌘A |
| Settings for All Apps… | ⌥⌘E (or ⌘,) | | Hide / Hide Others / Show All | ⌘H / ⌥⌘H / ⌥⇧⌘H |
| Close | ⌘W | | Minimize / Zoom / Bring All to Front | ⌘M / ⌃⌘Z / ⌃⌘F |

The launched PowerPC app runs in the modern userspace of macOS and is almost fully integrated.

More features:

* **PowerPC screen savers** run full screen and in the System Settings preview
  ([docs/SAVERS_WIDGETS.md](docs/SAVERS_WIDGETS.md)).
* **Old "Mac OS Standard" (HFS) disc images** - Older CD images such as AppleWorks 6 are automatically converted
  to HFS+ when mounted from Behistun Launcher since HFS support was dropped in macOS Catalina
  ([docs/HFS_DISCS.md](docs/HFS_DISCS.md)).
* **PowerPC Preference Panes** open from **File › Preference Panes…** – Adobe Version Cue CS2's, for
  example ([docs/PREFERENCE_PANES.md](docs/PREFERENCE_PANES.md), [docs/VERSION_CUE.md](docs/VERSION_CUE.md)).
* **Support for full-screen games**
* **Sharp text on Retina displays** *(experimental)*: **File › Sharp Text on Retina Displays** draws
  PowerPC windows at 2x. What apps draw with Quartz becomes drawn at 2x; QuickDraw drawing stays at 1x.
* **Menu bar apps**: a PowerPC app's menu bar items (NSStatusItem), text or icon, show in macOS's menu
  bar. Menu-bar-only (agent) apps and apps that switch between the two are supported.

Every run writes a log you can open with **Show Log** (in `~/Library/Logs/Behistun`); crash and hang reports go to `~/Library/Logs/Behistun/Reports`. Common problems and their fixes:
[docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

Dashboard widgets are also supported through Behistun Panel.  Behistun Panel is an overlay or window that emualates the look and functionality of the classic Mac OS X dashbaord and allows you to run widgets on it.  Please note that
most Dashboard widgets rely upon ancient versions of HTML, CSS, JS, and potentially dead backend servers.  Compatibility and functionality of widgets is extremely mixed.

<p align="center">
  <img src="docs/images/screenshot-behistun-panel.png" width="80%" alt="Behistun Panel">
</p>

## How It Functions

* **ppcx** (`translator/`) maps a 32-bit PowerPC address space into a native process, loads Snow
  Leopard's PowerPC dyld, frameworks and the app into it, and runs them with an interpreter and a JIT to arm64, with G4 semantics: AltiVec, fused multiply-add and the PowerPC commpage.
* It stands in for the Mac OS X 10.6 kernel: PowerPC system calls, Mach traps and messages, threads, signals and exceptions are carried out by this Mac or by ppcx itself.
* Where the 10.6 frameworks cannot talk to today's services, ppcx answers those framework calls with this Mac's own frameworks: window backing stores, the menu bar, the pasteboard, Core Audio and CoreMIDI, Apple Events, printing. OpenGL goes through gl4es and ANGLE to Metal.
* Services macOS no longer provides in a form 10.6 understands (pasteboard, font server,
  coreservicesd) run as translated 10.6 daemons, started on demand by launch agents named
  `com.behistun.ppc.*`.

More: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## For Developers and Power Users

<details>
<summary><b>Command-line PowerPC tools</b></summary>

PowerPC command-line programs run through the `behistun` command (typed directly, macOS refuses them with *Bad CPU type in executable*):

```sh
/Library/Behistun/behistun /path/to/ppc-tool arg1 "arg 2"
some-command | /Library/Behistun/behistun /path/to/ppc-filter > out.txt
```

The tool gets its arguments, environment and current folder, standard input, output and error, and`behistun` exits with the tool's exit status, so it works in scripts and pipelines. To type just atool's name, put `behistun` on your `PATH` (`sudo ln -s /Library/Behistun/behistun /usr/local/bin/behistun`) or wrap the tool in a two-line script:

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

Everything Setup does can be done manually. `import/dvd/import_from_dvd.sh --dvd DISC.iso --updates
FOLDER Behistun-SL-export.tar.gz` makes the Snow Leopard export from a disc image (the updates are listed, with sizes and Apple's URLs, in `import/dvd/updates.tsv`), and
`sudo ./install.sh --system Behistun-SL-export.tar.gz` installs it for every user.  Without administrator rights, `./install.sh EXPORT` installs into `~/Library/Behistun`. `install.sh --update` re-installs this repository's files into an existing install; `uninstall.sh` (`--system` for the shared install) removes it. PowerPC Java: `import/java/README.txt`.

`PPCX_*` and `OAH_*` environment variables switch individual fixes off or turn on tracing:
[docs/ENVIRONMENT.md](docs/ENVIRONMENT.md), [translator/README.md](translator/README.md).
</details>

<details>
<summary><b>Building from source</b></summary>

The prebuilt binaries in `bin/` are built from `src/` and `translator/` with the Command Line Tools on macOS 27:

| Component | Command |
|---|---|
| `ppcx`, the translator | `translator/build.sh` |
| `Behistun Launcher.app`, with Behistun Setup | `src/launcher/build.sh` |
| `rlaunch`, `libppcexec.dylib`, savers, preference panes, Version Cue helpers | `src/*/build.sh` |
| the installer package | `tools/mkpkg.sh VERSION` → `dist/Behistun VERSION.pkg` |

`bin/SOURCES.sha1` records which sources each prebuilt file was built from. After copying a rebuilt file into `bin/`, run `tools/binstamp.sh --update NAME`; `tools/binstamp.sh --check` lists files whose sources changed since, and `tools/mkpkg.sh` refuses to build while any are listed.

To try Behistun Setup from a checkout without touching the installed copy, start the Launcher's executable with `BEHISTUN_SETUP_KIT=<this repository>` and `BEHISTUN_SETUP_TEST_ROOT=<an empty folder>`: Setup then installs into that folder, without a password.

Tests: `tests/difftest.sh` (PowerPC programs compared with Snow Leopard's own output),
`tests/behave_all.sh` (GUI apps, through `tools/hostui`) and the probes in `tests/goldengate/`.
</details>

## Future Plans

The current future plans are to continue to try to develop this into a more mature product if there's demand for it.  As more applications are tested under it, more gaps will be undoubtedly found and will need to be resolved.  As Apple continues to update macOS, new issues and gaps will undoubtedly arise and need to be fixed too.

In addition to the Classic subsystem currently in development progress, a 64-bit PowerPC subsystem and a 32-bit Intel subsystem is planned.

Further reverse engineering of the needed dependencies Behistun uses, to do things like potential modify the UI they draw to make it look more current (as an option) or to mod-in full Retina support is desired.

A long term desire would be to completely reverse engineer all of the dependencies that Behistun's various subsystems rely upon and remove the need for them.  This would allow for much greater flexibility in integrating these applications into the modern macOS user space, modding them, and allow for easy ports of Behistun onto other platforms.  However, this would be a momental task even with the assistance tools currently available nowadays and would require a lot of work to ensure compatability with everything.  This project is already quite complex without this potentially added part.

## Legal

Behistun is not affiliated with Apple. Mac OS, Mac OS X, OS X, macOS, and the frameworks and libraries Behistun uses are Apple's software. They are taken only from a copy that the end user provides for interoperability with PowerPC software. Third-party apps shown in the screenshots belong to their owners. Mac OS X libraries and frameworks are only allowed to run on geniune Macs and not emulators or virtual machines operating under non-Apple hardware.

The OpenGL-on-Metal libraries in `bin/gl/arm64` are third-party: gl4es (MIT) and ANGLE (BSD
3-clause, from Electron's macOS release); their licenses and notices are in
[third_party/README.md](third_party/README.md) and `bin/gl/NOTICES.txt`, which is installed next to
them. Everything else in this repository is under the MIT License ([LICENSE](LICENSE)).
