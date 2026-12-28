# Behistun Subsystem for Classic (Mac OS 9 applications)

Behistun has two subsystems, and Behistun Setup asks which one to install:

- **Behistun Subsystem for 32-bit Mac OS X PowerPC** runs Mac OS X applications for PowerPC Macs. It is made from your Snow Leopard disc.
- **Behistun Subsystem for Classic** runs Mac OS 9 applications beside your macOS applications, with Apple's own Classic from Mac OS X 10.4 Tiger.
  It is made from your Tiger disc and your copy of Mac OS 9. PowerPC and 68K applications both work.

Neither needs the other. With both installed they run at the same time, and each opens its own applications. When you open an application whose
subsystem isn't installed, Behistun says so and offers to open Setup.

## What you need

- **The Mac OS X 10.4 Tiger (PowerPC) installation DVD or 4-CD set** (Disc 1, plus Disc 2 if you need non-English languages), a disc image of them (`.iso`, `.cdr`, `.dmg`, `.toast`), another partition or disk with Mac OS X Tiger installed onto it, or another PowerPC Mac that runs Tiger (Setup has an Export Kit for it). The retail Tiger DVD is archived at the Internet Archive ([Mac OS X 10.4 Tiger Retail DVD](https://archive.org/details/macosx10.4tigerretaildvd) — Setup links to it). Intel versions of Mac OS X Tiger do not contain these files.
- **A Mac OS 9 System Folder, 9.1 or later.** Setup finds one on a disk of this Mac, or installs one from a Mac OS 9 installer package or from a disc image such as
  *Mac OS 9 Install Disc.iso*; Setup links to places that archive them, the Internet Archive first. When the disc has several languages, yours is selected. You can
  skip this step and come back to it later. No particular package is needed. The Mac OS 9 retail CD, which starts up a real Mac, can't be used.

No Apple software is included.

## Setting it up

In Behistun Setup choose **Behistun Subsystem for Classic**. Behistun Launcher opens Setup by itself when nothing is installed yet; to add Classic
later, choose **File › Behistun Subsystem for Classic…**. Once it is installed, the **9** button in the toolbar opens the same window. Tiger's part goes into `/Library/Behistun/Classic` (about 900 MB), so an administrator's
password may be needed. Mac OS 9 is yours alone: it is a disk image in `~/Library/Application Support/Behistun Subsystem for Classic`.

Installing Mac OS 9 again, in another language for example, makes another disk with a name of its own, such as *Mac OS 9 (Deutsch)*. Tiger's Classic pane lists them all. A disk that
isn't mounted is mounted when Classic starts, and when you open something on it from Behistun Launcher or with a launcher.

Setup asks for the size of that disk. To change it later, choose **File › Mac OS 9 Disk Size…** in the Classic subsystem window. Classic stops for it and
starts again; what is on the disk stays.

macOS may ask whether Behistun Subsystem for Classic can use your Desktop, Documents or Downloads folder. Allow it if you want Mac OS 9 to see the files there.
Classic also works if you don't.

## Opening applications

- In **Behistun Launcher**: Classic Mac OS applications (68K and PowerPC) are detected automatically with their original Mac OS 9 icons — select one and click **Open**.
- In the Finder: **Open With › Behistun Subsystem for Classic**, or **Services › Open in Classic**, from the Control-click (right-click) menu.
- In the Classic subsystem: **Open…**
- Drop it on the icon of Behistun Launcher, in the Dock or in the Finder. That works for Mac OS X applications as well.
- In Terminal: `/Library/Behistun/behistun "/path/to/application"`

To open a document with a Mac OS 9 application, drop it on the application's icon in the Dock, on its row in Behistun Launcher, or on a launcher of it.
Dropping it on the application itself in the Finder doesn't work: macOS sees a file there, not an application, and copies the document next to it.

### Applications that run in both

Many Carbon applications run in Mac OS X and in Mac OS 9. They open in the Mac OS X subsystem when it is installed, and in Classic when it isn't.
To use Classic for one of them, Control-click it in Behistun Launcher:

- **Open in Classic** opens it there this time.
- **Always Open in Classic** makes that its setting. It is also in **App Settings…**, under Classic.

The two items are available only for applications that contain a program for Mac OS 9.

### Good to know

A plain double-click on a Mac OS 9 application doesn't work: macOS refuses Mac OS 9 applications before Behistun is asked. Files that were downloaded make macOS show
its usual question the first time.

Classic starts automatically in about 10–15 seconds, showing Apple’s Classic startup window. (Without that window it is about five seconds faster:
`defaults write io.github.behistun.classic NoStartupWindow -bool YES`.) Each application gets its own icon in the Dock while it runs.

Text and pictures can be copied and dragged both ways, between Mac OS 9 windows and Mac applications or the desktop, where they become clippings or
pictures. A program needs enough memory of its own for a large picture, and SimpleText has little.

A Mac OS 9 installer that quits all other programs quits the Mac OS 9 ones only, and its Restart button restarts Classic, not the Mac.
Apple's own Mac OS 9 installer works in Classic too, onto another disk than the one Classic runs from. Take care with it: check the disk it has
chosen, and don't let it go on to *Apple Software Restore*, which can erase disks.

Mac OS 9 applications see the disks that the Finder shows: Mac OS Extended, APFS, FAT32, exFAT, read-only and network disks, large ones too. Disks connected or
ejected while Classic runs appear in and disappear from Open and Save dialogs. macOS asks once for each kind (removable, network). A disk can't be ejected while a Mac OS 9 program has a
document from it open; a network disk may stay in use until Classic is stopped.

Mac OS 9 in other languages works, with typing, file names, copied text and printing (checked with Japanese). Characters that Mac OS 9 doesn't have
arrive as question marks.

Some games ask macOS for **Input Monitoring**, because they read the keyboard directly. It is your choice.

When Classic stops, programs with unsaved documents ask first; if you cancel there, Classic goes on. Stop Classic in the Classic subsystem window, or in Tiger's own Classic pane: Behistun Launcher lists it under **Preference Panes** once Classic is set up.

## Launchers

**File › Make Launcher…** in the Classic subsystem makes a Mac application that opens a Mac OS 9 program, with its icon, in `~/Applications/Behistun`. It is like
an alias: the program stays where it is and isn't changed. Launchers go into the Dock, open with a double-click and take documents: drop
files on them, or use **Open With** in the Finder. One can also set
the number of colors, which goes back when the program quits. Behistun Launcher makes them as well, with **Make Launcher**. (**Patch** is for applications
that run in Mac OS X, Carbon ones included. Mac OS 9 applications can't be patched.)

## Colors, 3D, networking and displays

<p align="center">
  <img src="images/screenshot-classicconfig.png" width="48%" alt="Behistun Subsystem for Classic window">
</p>

- **Colors** in the Classic subsystem window gives Mac OS 9 256 colors, thousands, or fewer, for programs that insist on it, also where macOS only
  has millions. Programs can switch by themselves too.
- **3D Graphics** chooses what draws OpenGL: Metal or this Mac's own OpenGL. Automatic is right for most Macs; try Metal in a virtual machine.
- All displays that are connected when Classic starts, up to 16, belong to Mac OS 9 as well. When one is unplugged, its windows move to the main
  display.
- A game that changes the resolution does so on one display only: the main one, or the one chosen in its own dialog. The others keep their resolution
  and their picture, and when it quits, all displays are back in their places. If a display has no 640 x 480, the game gets the next larger
  size, with a black border. Some games (Nanosaur) insist on thousands of colors on the *main* display even when they run on another one, on a real Mac
  as well: choose Thousands of Colors in the Classic subsystem first.
- On a MacBook with a camera housing (notch), Classic's menu bar is shown directly below the notch with a black bar over the notch area whenever a Classic app is active, without changing your display resolution. When you switch to a native macOS app, the black bar and Classic menu bar hide so your normal macOS menu bar works as usual (`PPCX_NOTCH=0` turns this off).
- **Networking**: Mac OS 9 shares this Mac's network connection through a user-space TCP/IP stack (no kernel extensions). To isolate Mac OS 9 from all network traffic, enable **File › Disable Network Access** in the Classic subsystem window (or set `CLASSIC_NO_NET=1`).
- **Mission Control & Show Desktop**: Classic windows participate in Mission Control, stay stable during Show Desktop, and stay on their assigned Spaces without bouncing between desktops.

## Printing

Print in a Mac OS 9 application makes a PDF in `/Users/Shared/Classic Paper` and opens it in Preview. Print it from there.

## Limits

- With about 56 windows open in Mac OS 9, further ones stay blank until others are closed.
- A display that is connected while Classic runs is used after Classic has been restarted.
- Mac OS 9 uses at most 3,840 pixels from left to right and keeps to the left part of a wider display. That counts real pixels; a Retina
  display's "looks like" size is what matters there. The display's own setting isn't changed.
- macOS doesn't read the original HFS format (Mac OS Standard) any more. Classic Setup reads disk images of such discs by itself. For the CD of an application,
  drop its image on Behistun Launcher first ([HFS_DISCS.md](HFS_DISCS.md)); Mac OS 9 then sees the disc.
- 3D (OpenGL and QuickDraw 3D RAVE) is drawn correctly but far slower than on a PowerPC Mac's own graphics card.
- Mac OS 9 programs that drive hardware themselves don't work, as in Apple's Classic.
- Keep the resource forks when you copy Mac OS 9 files: use the Finder or `ditto`, or an archive such as StuffIt.

## Removing it

Open Setup from the Classic subsystem window and click **Remove Behistun Subsystem for Classic…**. Its folder, with the Mac OS 9 disk and everything you put on it, goes to the
Trash. With both subsystems installed, **Uninstall** in Behistun Launcher also asks whether to remove everything or only one of them. It keeps your
folder with Mac OS 9, and Classic has to be stopped first. In Terminal: `/Library/Behistun/uninstall.sh --only classic` (or `--only macosx`).

Logs are in `~/Library/Logs`, in files that start with `Classic`.

## For developers

`/Library/Behistun/Classic` has the layout of a Mac OS X 10.4 disk, plus links to `ppcx`, `gl` and `native` one level up. `PPCX_ROOT` set to it makes
`ppcx` use Tiger's files. The three agents `com.behistun.classic.*` start on demand. `install.sh --base` installs what both subsystems share, without Snow Leopard.

`classic/build-ppc.sh` builds the PowerPC parts on Mac OS X 10.6 into `classic/ppc`, and `classic/build-app.sh` the application. The
kernel's side, which Apple calls the Blue Box, is `translator/src/bluebox.c`. `classic/app/shim.conf` has the settings; a copy of it in
`~/Library/Application Support/Behistun Subsystem for Classic` is used instead.
