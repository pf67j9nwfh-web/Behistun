# How Behistun works

## The pieces

```
 PowerPC app (.app, CFM or Mach-O) or PowerPC tool
        │  launched by: Behistun Launcher · a patched app's native stub (rlaunch) · a launcher app · ROOT/behistun
        ▼
 ROOT/behistun (shell)  ── the guest search paths (XYLD_*), OAH_GTB, the per-app settings
        ▼
 ROOT/ppcx (native arm64)
   │   reserves a 4 GB guest address space (ppcx64: 256 GB); loads the program and Snow Leopard's PowerPC dyld,
   │   which loads the PowerPC libraries and frameworks from the guest tree as on 10.6
   │   runs PowerPC code: an interpreter and a block JIT to arm64 (AltiVec, the commpage)
   │   stands in for the 10.6 kernel: BSD system calls, Mach traps and messages, threads,
   │   signals, exception ports, memory (converted to this Mac's, or done by ppcx itself)
   │
   ├── guest tree (ROOT/System, ROOT/usr, ROOT/Library): Snow Leopard's PowerPC frameworks,
   │   thinned to their PowerPC slices; some patched (small fixes, import/patches)
   ├── gtb/ overlay: HIToolbox, QD, CoreGraphics, Security, AE, AGL copies whose window-server
   │   calls ppcx answers ("guest toolbox" mode, the default)
   └── native answers (translator/src): where the 10.6 frameworks cannot talk to today's
         services, ppcx hooks the guest functions and answers them with this Mac's own:
         • window server (cgs.c, cgs_win.h): windows and backing stores, events, activation,
           the menu bar (through AppKit), the Dock, cursors, display modes
         • OpenGL / CGL / AGL (gl.c, glmetal.c): this Mac's OpenGL, or gl4es and ANGLE on Metal
         • audio and MIDI (au.c, snd.c, midi.c): the HAL, output units, the Sound Manager, CoreMIDI
         • Launch Services, Apple Events, the pasteboard, drag and drop, speech, keychain,
           Authorization, printing, IOKit and HID (ls.c, aen.c, clip.c, dnd.c, speech.c, svc.c, ...)
         • diagnostics: crash and hang reports, SIGUSR2 thread dumps, PPCX_* traces
```

Services that macOS no longer offers in a form 10.6 or 10.4 code understands run as translated daemons
under ppcx, started by per-user launchd agents (`com.behistun.ppc.pboard`, `.coreservicesd`,
`.fontd`, `.fontworker` for Snow Leopard, and `com.behistun.classic.*` for Classic). They start on
demand and exit 30 seconds after the last guest app quits.

**Behistun Subsystem for Classic** (`classic/`) uses the same `ppcx` translator pointed at a Tiger
10.4 guest root (`/Library/Behistun/Classic`) to run Apple's `TruBlueEnvironment`, with kernel/Blue
Box emulation in `translator/src/bluebox.c` and user-space TCP/IP networking in `translator/src/bbnet.c`.

## Launch paths

| How the user starts it | What runs |
|---|---|
| Behistun Launcher → Open | `ROOT/behistun App.app` (posix_spawn, log to ~/Library/Logs/Behistun) |
| Patched app, double-click | the app's main executable is now fat: original PowerPC slice + a native arm64 stub (`rlaunch`). macOS runs the stub, which execs `ROOT/behistun` on the same bundle; ppcx runs the PowerPC slice. The process belongs to the app (Dock icon, permission prompts, Force Quit). |
| Launcher app in ~/Applications/Behistun (or /Applications/Behistun) | a small native bundle (`mkwrapper.sh`) whose `launcher.sh` runs `ROOT/behistun` with the app |
| Terminal | `ROOT/behistun /path/App.app` or a PowerPC tool |

A launcher app's Info.plist names its PowerPC app (`BehistunGuestApp`); a launcher or patched app
can carry settings in `Contents/Resources/behistun.env`; a patched app keeps its original executable
as `Contents/Resources/behistun-original-executable` (a CFM app: its Info.plist as
`behistun-original-Info.plist`, with the stub `Contents/MacOS/behistun-launch`).

## The import

`import/sl/export_from_sl.sh` (on Snow Leopard) copies each file listed in
`import/manifest.tsv.gz` (about 122,600 entries: path, how to copy it, size, SHA-1), thins
universal binaries to their PowerPC slice, and checks every checksum. `import/dvd/import_from_dvd.sh`
makes the same export on this Mac from a Snow Leopard install disc image and Apple's 23 updates
(`import/dvd/updates.tsv`: name, size, Apple's URL): it opens the image with hdiutil, unpacks the
disc's and the updates' packages with xar, cpio and ditto, then runs `export_from_sl.py` over the
unpacked system as Snow Leopard's own Python 2.6 under ppcx, so it needs nothing beyond macOS itself.
Files a 10.6.3 disc has in another build than the reference 10.6.8 system (about 3,400) and files it
does not have (about 7,900: developer tools, Python sources) are listed, not errors.

`install.sh` unpacks it, applies `import/patches/**/*.rpatch` (sparse patches holding only the
bytes this project changed, each checked by SHA-1 before and after), builds the gtb overlay, then
verifies the result against `import/expected.sha1`. Behistun Setup (`src/launcher/setup.m`)
gathers the files (the disc image or an export, the updates, PowerPC Java; downloads from Apple into
~/Behistun Downloads) and runs the disc import, `install.sh --system` and the Java install as one
script with one administrator password, following its `==>` lines for the progress bar.

## Bridges

`bridges/bridges.spec` lists `LIBRARY Function KIND:` lines, from Behistun's first engine. Today
two parts of it are used: `genbridges.py` writes `bridges_patch.sh`, whose `gtb/` lines mark the
guest-toolbox copies, and `translator/tools/gen_cgs_names.py` makes ppcx's list of window-server
functions (`cgs_names.h`) from its CoreGraphicsG lines. IDs are given in file order, so **new
lines go at the end**. `bridgepatch.py` always starts from `LIB.prebridge`, so re-running it is
safe.

## Where to look in the source

| File | Area |
|---|---|
| `translator/src/main.c`, `loader.c`, `mem.c` | start-up, loading, guest memory |
| `cpu.c`, `altivec.c`, `jit.c`, `commpage.c`, `hle.c` | running PowerPC code |
| `sys.c`, `attr.c`, `mach.c`, `thread.c`, `sig.c`, `gexc.c`, `proc.c` | the 10.6 kernel's side: system calls, Mach, threads, signals, processes |
| `guest.c`, `bridge.c` | hooks on guest functions; functions answered natively |
| `cgs.c`, `cgs_win.h`, `appkit.c` | window server, menu bar, activation, cursors |
| `gl.c`, `glmetal.c`, `arbfix.c`, `cvl.c` | OpenGL / CGL / AGL, Metal, display links |
| `au.c`, `snd.c`, `midi.c`, `speech.c` | Core Audio HAL and output units, Sound Manager, CoreMIDI, speech |
| `ls.c`, `aen.c`, `uti.c`, `clip.c`, `dnd.c`, `fse.c` | Launch Services, Apple Events, UTIs, pasteboard, drag and drop, FSEvents |
| `svc.c` | keychain, Authorization, printing, power, Help, icons, IOKit, HID, Display Manager |
| `src/launcher` | Behistun Launcher and Behistun Setup |
| `translator/src/bluebox.c`, `bbnet.c` | Classic (Mac OS 9) Blue Box kernel emulation and user-space networking |
| `classic/` | Behistun Subsystem for Classic app, Tiger importer, Classic setup, and shims |
| `src/rlaunch` | the native front end of launcher apps and patched apps |

More: [translator/README.md](../translator/README.md).
