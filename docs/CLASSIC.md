# Behistun Subsystem for Classic (Mac OS 9)

**Behistun Subsystem for Classic** lets you run Classic Mac OS (Mac OS 9) applications — both PowerPC and 68k — directly alongside your modern macOS windows on Apple Silicon Macs. It runs Apple's Classic Environment (`TruBlueEnvironment`) from Mac OS X 10.4 Tiger through Behistun's `ppcx` translator, integrating Mac OS 9 apps into your desktop, Dock, clipboard, printing, Mission Control, and multi-monitor setup.

Behistun currently includes three independent subsystems, and **Behistun Setup** lets you install whichever ones you need:

- **Behistun Subsystem for 32-bit PowerPC Mac OS X** — runs 32-bit PowerPC Mac OS X applications using files extracted from Mac OS X 10.6 Snow Leopard.
- **Behistun Subsystem for 64-bit PowerPC Mac OS X** — runs 32- and 64-bit PowerPC Mac OS X applications using files extracted from Mac OS X 10.5 Leopard.
- **Behistun Subsystem for Classic** — runs PowerPC and 68k Mac OS 9 applications using files extracted from Mac OS X 10.4 Tiger (PowerPC) and your copy of Mac OS 9.

These subsystems are completely independent of each other — you do **not** need Snow Leopard or Leopard installed to use Classic. When multiple subsystems are installed, they can run side by side, and if you try to open an application whose subsystem isn't installed yet, Behistun will let you know and offer to open Setup.

> **No Apple software is included.** **Behistun Setup** guides you through extracting the required files from your own Tiger and Mac OS 9 media.

## Requirements

| | |
|---|---|
| **Mac OS X 10.4 Tiger (PowerPC)** | A PowerPC Mac OS X 10.4 Tiger install DVD or 4-CD set (Disc 1, plus Disc 2 for non-English languages) as a disc image (`.iso`, `.cdr`, `.dmg`, `.toast`), a disk/partition with PowerPC Tiger installed, or a Tiger Export Kit archive from a PowerPC Mac running Tiger. The retail Tiger DVD is archived on the Internet Archive ([Mac OS X 10.4 Tiger Retail DVD](https://archive.org/details/macosx10.4tigerretaildvd) — Setup links to it). Intel versions of Mac OS X Tiger do not include the Classic Environment files. |
| **Mac OS 9 (9.1 or later)** | A Mac OS 9 System Folder on this Mac, a Mac OS 9 installer package (or `.zip`), or a Classic-compatible disc image such as [Mac OS 9 Install Disc on Internet Archive](https://archive.org/details/macos9installdisc) — Setup links to it and automatically selects your language when multiple languages are present. You can skip this step during setup and add Mac OS 9 later. Note that a retail Mac OS 9 boot CD (designed to start up a real PowerPC Mac) cannot be used directly. |
| **Disk Space** | About 3 GB total (~900 MB for Tiger's Classic files in `/Library/Behistun/Classic`, plus your Mac OS 9 disk image). |

## Setting It Up

1. Open **Behistun Setup** (it launches automatically if no subsystems are installed yet, or open it anytime from **File › Behistun Setup…** in Behistun Launcher) and choose **Behistun Subsystem for Classic**. Once Classic is installed, you can also open the Classic window from **File › Behistun Subsystem for Classic…** or by clicking the **9** button in Behistun Launcher's toolbar.
2. Provide your **Mac OS X 10.4 Tiger (PowerPC)** media (DVD, 4-CD set, Tiger disk, or Tiger Export Kit archive). Tiger's files are installed in `/Library/Behistun/Classic` (~900 MB) for all users, so macOS will ask for your administrator password.
3. Provide your **Mac OS 9** installer package, disc image, or existing System Folder, and pick the size for your Mac OS 9 disk image. Your Mac OS 9 disk image is stored per-user in `~/Library/Application Support/Behistun Subsystem for Classic`.

**Multiple Mac OS 9 disks:** Installing Mac OS 9 again (for example, in another language) creates a separate disk image with a distinct name such as *Mac OS 9 (Deutsch)*. Tiger's Classic preference pane lists all of them, and any unmounted disk image is mounted automatically when Classic starts or when you open an app stored on it.

**Resizing the disk image later:** Choose **File › Mac OS 9 Disk Size…** in the Classic subsystem window. Classic stops briefly, resizes the image while keeping all your files intact, and starts back up.

**Folder permissions:** macOS may ask whether Behistun Subsystem for Classic can access your Desktop, Documents, or Downloads folders. Allow access if you want Mac OS 9 apps to see files in those locations; Classic still works if you decline.

## Opening Applications

You can launch Classic Mac OS applications in several ways:

- **Behistun Launcher:** Both 68k and PowerPC Classic apps are detected automatically with their original Mac OS 9 icons — select an app and click **Open**.
- **Finder:** Control-click (right-click) the app and choose **Open With › Behistun Subsystem for Classic** or **Services › Open in Classic**.
- **Classic Subsystem Window:** Click **Open…**.
- **Drag and Drop:** Drop a Mac OS 9 app onto the **Behistun Launcher** icon in the Dock or Finder (this works for PowerPC Mac OS X apps too).
- **Terminal:** Run `/Library/Behistun/behistun "/path/to/application"`.

To open a document with a Mac OS 9 application, drop the file onto the running app's Dock icon, its row in Behistun Launcher, or a standalone launcher created with **Make Launcher**. Dropping a document directly onto a Classic app in Finder won't work because modern macOS treats Classic apps as regular files rather than executables.

### Carbon Applications (Mac OS X and Mac OS 9)

Many Carbon applications can run under both PowerPC Mac OS X and Classic. By default, Behistun opens them in a PowerPC Mac OS X subsystem when one is installed, and falls back to Classic otherwise. To run a Carbon app in Classic instead, Control-click it in Behistun Launcher:

- **Open in Classic** — launches it in Classic for this run.
- **Always Open in Classic** — saves Classic as the default for that app (also configurable in **App Settings…** under Classic).

These options only appear for applications that include a Classic/Mac OS 9 binary.

## Running and Using Classic

- **Double-clicking in Finder:** Plain double-clicking a Mac OS 9 app in Finder is blocked by modern macOS before Behistun is invoked. Use Behistun Launcher, **Open With**, or a standalone launcher instead. Downloaded files will show macOS's standard quarantine prompt the first time you open them.
- **Startup and Dock:** Classic starts automatically in about 10–15 seconds, displaying Apple's Classic startup window. Each running Mac OS 9 app gets a dedicated Dock icon. To skip the startup window and save roughly 5 seconds, run:
  ```sh
  defaults write io.github.behistun.classic NoStartupWindow -bool YES
  ```
- **Clipboard and Drag-and-Drop:** Text and images can be copied, pasted, and dragged both ways between Mac OS 9 windows and modern macOS apps or the desktop. Copying large images requires the receiving Mac OS 9 app to have enough memory allocated (SimpleText, for example, has a very small default allocation). You can silence clipboard copy warnings with **File › Hide Clipboard Alerts**.
- **Disks and Volumes:** Mac OS 9 apps see the same drives as Finder — APFS, Mac OS Extended (HFS+), FAT32, exFAT, read-only images, and network shares, including large modern volumes. Volumes mounted or ejected while Classic is running update dynamically in Open and Save dialogs (macOS prompts once per volume type). A volume cannot be ejected while a Mac OS 9 app has a file open on it, and network shares may remain in use until Classic stops.
- **Control Strip:** The Mac OS 9 Control Strip is supported, though standard Mac OS 9 discs only install it on PowerBooks and iBooks. If you have the files, copy `Control Strip` into `System Folder/Control Panels`, `Control Strip Extension` into `System Folder/Extensions`, and the modules into `System Folder/Control Strip Modules`, then restart Classic. Laptop hardware modules and Location Manager modules do not apply in Classic.
- **Classic Installers:** A Mac OS 9 installer that closes other open apps only closes Mac OS 9 apps, and clicking Restart only restarts Classic — not your Mac. Apple's Mac OS 9 installer can also run inside Classic to install onto another disk; double-check the target volume and avoid launching *Apple Software Restore*, which can erase disks.
- **Languages:** Non-English versions of Mac OS 9 work for typing, filenames, clipboard sharing, and printing (tested with Japanese). Characters outside Mac OS 9's character set appear as question marks.
- **Input Monitoring:** Some games read the keyboard directly and trigger a macOS **Input Monitoring** prompt; granting permission is up to you.
- **Stopping Classic and Menu Bar Status:** Stopping Classic prompts any Mac OS 9 apps with unsaved documents first (canceling keeps Classic running). Stop Classic from the Classic subsystem window or from Tiger's Classic preference pane (available under **File › Preference Panes…** in Behistun Launcher). Enabling **File › Show Classic in the Menu Bar** (or **Show Classic status in menu bar** in the Classic preference pane) adds a status icon to the macOS menu bar while Behistun Subsystem for Classic is running.

## Launchers

**File › Make Launcher…** in the Classic subsystem window (or **Make Launcher** in Behistun Launcher) creates a native macOS wrapper app in `~/Applications/Behistun` with the Mac OS 9 app's original icon. The original Classic app stays untouched wherever it lives. These launchers can be double-clicked in Finder, pinned to the Dock, assigned via **Open With**, and given dropped documents — and they can optionally switch color depth automatically while the app runs. (**Patch** only applies to Mac OS X applications, including Carbon apps; pure Mac OS 9 apps cannot be patched.)

## Colors, 3D Graphics, Networking, and Displays

<p align="center">
  <img src="images/screenshot-classicconfig.png" width="48%" alt="Behistun Subsystem for Classic window">
</p>

- **Colors:** Switch Mac OS 9 to 256 colors, thousands, or fewer directly from the Classic subsystem window for software that requires lower color depths, even on modern displays that only expose millions of colors. Apps that switch color depths programmatically also work.
- **3D Graphics:** Choose between **Metal** (via gl4es and ANGLE) and the Mac's native OpenGL for 3D rendering (QuickDraw 3D, RAVE, and OpenGL). **Automatic** is best for most Macs; choose **Metal** if you are running inside a virtual machine.
- **Multi-Monitor Support:** Up to 16 displays connected when Classic starts are available to Mac OS 9. Unplugging a display automatically moves its Classic windows back to the main display.
- **Full-Screen Games and Resolution Switching:** Games that change display resolution only affect a single display (the main display or whichever display the game selects), leaving other monitors untouched and restoring everything when the game exits. If a display doesn't support 640 × 480, Behistun picks the next larger mode and letterboxes it. Some games (such as Nanosaur) require thousands of colors on the *main* display even when running on a secondary monitor — set **Thousands of Colors** in the Classic subsystem window first.
- **Notched MacBook Displays:** On MacBooks with a camera housing (notch), Classic places its menu bar directly below the notch and draws a black bar across the notch area whenever a Classic app is active, without changing your display resolution. Switching to a modern macOS app hides both so the standard macOS menu bar works normally (`PPCX_NOTCH=0` disables this behavior).
- **Networking:** Mac OS 9 shares your Mac's network connection through a user-space TCP/IP stack (no kernel extensions required). You can control what Mac OS 9 is allowed to reach in Behistun Launcher under **Settings for All Apps… › Network access for Classic**: everything, the local network (this Mac and other local devices), this Mac only, or nothing at all. Because Mac OS 9 shares the host's address, servers running on this Mac can be reached from Classic at `169.254.0.1`.
- **Modern TLS / Secure Connections:** Because modern servers reject the legacy encryption built into Mac OS 9 apps, Behistun proxies HTTPS, secure mail, and news connections using modern macOS TLS and certificate validation. Mac OS 9 apps see a certificate issued by "Behistun Subsystem for Classic" and prompt you to trust it. To trust it permanently, open `http://169.254.0.2/` in your Mac OS 9 browser (if Internet Explorer asks for a certificate list password, you can leave it blank). If a server cannot be proxied, the app falls back to connecting directly. Protocols requiring SSL 2 only or STARTTLS are not proxied. You can turn this off in **Settings for All Apps… › Use the old encryption libraries in Classic**.
- **Mission Control & Show Desktop:** Classic windows appear in Mission Control, stay stable during Show Desktop, and remain on their assigned Spaces without bouncing between desktops.

## Printing

Printing from any Mac OS 9 application saves a PDF to `/Users/Shared/Classic Paper` and opens it automatically in Preview, where you can print or save it normally.

## Known Limits

- **Window Limit:** Opening more than roughly 56 windows simultaneously in Mac OS 9 causes additional windows to stay blank until earlier ones are closed.
- **Hot-Plugging Displays:** A monitor connected *after* Classic has already started is only recognized after restarting Classic. Until then, dragging a Classic window to that monitor in Mission Control snaps it back.
- **Maximum Desktop Width:** Mac OS 9 caps its desktop width at 3,840 pixels and stays on the left side of wider displays (measured in effective/scaled "looks like" resolution on Retina displays, without altering macOS's display settings).
- **Original HFS (Mac OS Standard) Discs:** Modern macOS no longer mounts original HFS volumes. Classic Setup reads HFS disc images automatically during setup; for application or game CDs, drop the disc image onto Behistun Launcher first ([docs/HFS_DISCS.md](HFS_DISCS.md)) to convert and mount it so Mac OS 9 can read it.
- **3D Performance:** OpenGL and QuickDraw 3D RAVE render accurately, though significantly slower than on original PowerPC graphics hardware.
- **Direct Hardware Access:** As with Apple's original Classic Environment, Mac OS 9 software that talks directly to hardware does not work.
- **Resource Forks:** When copying Mac OS 9 files, preserve resource forks by using Finder, `ditto`, or a Mac-aware archive format such as StuffIt.

## Removing Classic

- **From the Classic subsystem window:** Open Setup and click **Remove Behistun Subsystem for Classic…**. This moves the Classic support folder (including your Mac OS 9 disk image and files) to the Trash.
- **From Behistun Launcher:** Choose **File › Uninstall Behistun…** to remove everything or only a specific subsystem (this keeps your Mac OS 9 folder intact; stop Classic first).
- **From Terminal:** Run `/Library/Behistun/uninstall.sh --only classic` (or `--only macosx` / `--only leopard` for the other subsystems).

Logs are saved in `~/Library/Logs` in files starting with `Classic` (primarily `~/Library/Logs/Classic.log`).

## For Developers

- `/Library/Behistun/Classic` mirrors a Mac OS X 10.4 Tiger filesystem layout, with symlinks to `ppcx`, `gl`, and `native` one level up. Setting `PPCX_ROOT=/Library/Behistun/Classic` directs `ppcx` to use Tiger's libraries.
- Three on-demand launch agents (`com.behistun.classic.*`) provide Classic's background services. `install.sh --base` installs the shared base components without requiring Snow Leopard or Leopard.
- `classic/build-ppc.sh` compiles the PowerPC shim components on Mac OS X 10.6 into `classic/ppc`, and `classic/build-app.sh` builds `Behistun Subsystem for Classic.app`.
- The kernel-side Blue Box emulation lives in `translator/src/bluebox.c`.
- Default settings live in `classic/app/shim.conf`; placing a copy in `~/Library/Application Support/Behistun Subsystem for Classic` overrides it.
