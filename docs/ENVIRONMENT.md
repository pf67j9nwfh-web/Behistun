# Environment variables

The easiest way: Behistun Launcher > File > App Settings (one app; also in the list's
right-click menu) or Behistun Launcher > Settings for All Apps (Cmd-,). The choices are kept in
`~/Library/Application Support/Behistun/Settings` (`global.env`, `apps/<bundle id>.env`: lines
`NAME=value`, `-` to cancel an All Apps value for one app) and the `behistun` script reads them at
every launch, whichever way the app is opened (Launcher, a patched app's double-click, a launcher
app). A value set in Terminal or in a launcher's `behistun.env` wins; `OAH_NO_SETTINGS=1` ignores the
files. Only `OAH_`, `PPCX_` and `VC_` variables are taken.

Set them for one run in Terminal (`PPCX_GLTRACE=1 /Library/Behistun/behistun /Applications/X.app`).
For a patched app, add `export NAME=value` lines to `X.app/Contents/Resources/behistun.env`; for
a launcher app, to `~/Applications/Behistun/X.app/Contents/Resources/behistun.env`.

ppcx reads several hundred `PPCX_*` switches, each described where it is read
(`grep -n 'getenv("PPCX_' translator/src/*`); most turn one fix off for bisecting a problem
(`PPCX_NO_...=1`) and are named in [translator/README.md](../translator/README.md) next to the
fix. The ones worth knowing are below.

## App Settings

What Behistun Launcher's App Settings window offers (`src/launcher/settings.json`):

| Variable | Effect |
|---|---|
| `OAH_GD_DEPTH=16\|32` | the color depth the app is told the main screen has (16 for apps that refuse to start without a thousands-of-colors screen; set for Kid Pix Deluxe 4) |
| `PPCX_NO_DMMODES=1` | the Display Manager finds no display modes, as the plain 10.6 code does here (by default the app gets this display's modes; Zoo Tycoon 2 needs them) |
| `PPCX_NOTCH=n` | Classic: treat the main display as one with a camera housing n points high (for tests); 0: Classic uses the whole display, with its menu bar behind the camera |
| `CLASSIC_NO_NET=1` | Classic: disable all Mac OS 9 network access (also toggled via **File › Disable Network Access** in Behistun Subsystem for Classic) |
| `PPCX_NO_NAMESCRIPT=1` | file names carry no script (language) hint, as macOS reports them today; Carbon's older calls then name Japanese files "???#1F1" |
| `PPCX_NO_MOVESYNC=1` | when macOS moves windows itself (the screen's size or arrangement changed), the app isn't told, and its clicks can land beside its buttons |
| `PPCX_NO_MODESWITCH=1` | a game's request to change the screen resolution is not carried out |
| `PPCX_GL_MAXTEXUNITS=n` | texture units OpenGL reports (8 by default; Zoo Tycoon 2 crashed with 16; 0: what the Mac has) |
| `PPCX_NO_CDIMAGE=1` | mounted disc images are not offered as a CD/DVD drive (games that check for their disc then do not find it) |
| `PPCX_NO_KEYLATCH=1` | games that poll the keyboard see only the keys held at that moment (by default a quick tap counts as held for 150 ms) |
| `PPCX_SND_IDLE_SECS=s` | seconds of silence before the Sound Manager's output stops until the next sound; 0 keeps it running |
| `PPCX_NCPU=n` | how many processors the app is told this Mac has (1 for programs that misbehave with many cores) |
| `PPCX_HIDPI=1` | Retina windows, experimental (also File > Sharp Text on Retina Displays for every app): twice the pixels; Quartz drawing sharp, QuickDraw at 1x |
| `PPCX_NO_REOPENFRONT=1` | opening the running app again (Finder, Spotlight) does not bring it to the front |
| `PPCX_NO_CLIPSYNC=1` | no copy and paste between the app and the rest of the Mac |
| `PPCX_NO_DND=1` | files dragged onto the app's windows are not accepted |
| `PPCX_ROOT_LOCKED=1` | the startup disk is reported as locked, as the sealed system volume is (installers then find no volume) |
| `OAH_NO_GTB=1` | the root's bridged HIToolbox / QuickDraw instead of the default guest-toolbox frameworks |
| `PPCX_NO_NETWORK=1` | the app reaches nothing outside this Mac: connect, sendto and sendmsg to any non-loopback IPv4/IPv6 address fail (network unreachable), DNS lookups fail (mDNSResponder refused), a server bound to the any-address listens on loopback only; loopback and local sockets work (App Settings > Network; `0` turns it off for one app when All Apps has it on) |
| `OAH_NET_DENY=a.b.c.d/n,...` | connections to those IPv4 networks fail at once (apps that retry a dead online service in a loop; iWeb gets 17.253.0.0/16 by default, `none` turns that off) |
| `OAH_RLAUNCH_MULTI=1` | opening the app while it runs starts another copy instead of bringing the running one forward |
| `PPCX_GLTRACE=n` | log OpenGL calls (the first n of each function; large logs) |
| `PPCX_EVTRACE=1` | log the window-server events handed to the app |
| `PPCX_TRACE=1` | log the app's system calls and Mach traps (2: and every instruction; very large logs) |
| `PPCX_PROF=1` | sample where the app's PowerPC code spends its time; the profile goes to the log at exit |

## The `behistun` script

| Variable | Effect |
|---|---|
| `OAH_NO_SETTINGS=1` | ignore the App Settings files |
| `OAH_GTB` | guest-toolbox mode (the default; set by the script unless `OAH_NO_GTB=1`) |
| `OAH_USE_CLASSIC=1` | open a Carbon application that also runs in Mac OS 9 with [Behistun Subsystem for Classic](CLASSIC.md) (App Settings: Always open in Classic) |
| `OAH_ALLOW_CLASSIC=1` | start a Mac OS 9 CFM app directly, without [Behistun Subsystem for Classic](CLASSIC.md) (by default `behistun` hands it over to that) |
| `OAH_ALLOW_NOPPC=1` | try to run a program that has no PowerPC code |
| `OAH_NO_SCRIPTRUN=1` | a shell script given directly is not run with Behistun's native bash and libppcexec |
| `OAH_KEEP_BUNDLE_LINK=1` | run a bundle reached through a symlink from the link, not its real path |
| `OAH_NO_CFPP=1` | do not set `CFProcessPath` for an app bundle |
| `OAH_NO_X11START=1` | leave `DISPLAY` alone (by default an X11 program gets XQuartz, started if needed) |

## Windows and the window server

| Variable | Effect |
|---|---|
| `OAH_NO_SETFRONT=1` | a UI-element app does not make itself the front app |
| `OAH_NO_STATUSBAR=1` | status items (menu bar apps) are not shown |
| `OAH_NO_DISABLEUPDATE=1` | the app's CGSDisableUpdate / CGSReenableUpdate are not passed to this Mac's window server |
| `OAH_WINDOW_SPACE_LEVEL=n` | the process's windows go into a window server space of their own at level n (the screen saver helper) |
| `PPCX_SWAPLOG=1` | window flushes and GL swaps a second, in the log |
| `PPCX_WINDUMP=dir` | at SIGUSR2, each ordered window's backing store as a picture file in dir |

## Installers and QuickTime

| Variable | Effect |
|---|---|
| `OAH_NO_PKGSHIM=1` | run `/usr/sbin/installer` directly, without Behistun's installer shim |
| `OAH_PKG_EMULATE=0\|1` | `0`: bundle-style .pkg packages always go to macOS's installer (which refuses them since macOS 27); `1`: always to Behistun's installer shim |
| `OAH_NO_QTFLASH=1` | QuickTime 6's Flash component (tools/install_qtflash.sh) is not registered |

## ppcx: running code, OpenGL, audio

| Variable | Effect |
|---|---|
| `PPCX_JIT=0` | the interpreter only (for comparing with the JIT) |
| `PPCX_JITSTATS=1` | JIT counts at exit (or SIGTERM) |
| `PPCX_JITMB=n` | megabytes of memory for translated code (Classic uses 128 at most); when it is full, the part filled longest ago is emptied and used again. A small number such as 4 tests that |
| `PPCX_FP=g4` | architected G4 FPSCR, NaN and VSCR behaviour instead of Snow Leopard Rosetta's (the reference of `tests/ppc`) |
| `PPCX_NO_ALTIVEC=1` | present a G3 (for tests) |
| `PPCX_GL=metal\|host` | OpenGL through gl4es and ANGLE on Metal, or this Mac's OpenGL (by default Metal where this Mac's OpenGL is unaccelerated, as in a virtual machine) |
| `PPCX_AU_RATE=hz` | the sample rate the guest sees for this Mac's audio device (44100 by default; `PPCX_AU_REALRATE=1`: the device's own) |
| `PPCX_AUTRACE=1` | log Core Audio HAL and output unit calls |
| `PPCX_MIDILOG=1` | log CoreMIDI calls |
| `PPCX_NO_HALIOPACE=1` | a HAL IOProc (GarageBand, Logic) called as the ring empties instead of once per buffer period (`PPCX_HALIO_PREFILL=frames`: silence queued first, 3072; `PPCX_HALIO_QUEUE=frames`: most queued, 4096) |
| `PPCX_NO_HALIO_RT=1` | a paced HAL IOProc on an ordinary thread with a flat 5 ms sleep instead of a real-time thread that wakes when its buffer is due |
| `PPCX_NO_HPXFREE=1` | a Mach vm_allocate's padding to the next host page is not freed with it (as before Dec 9: daemons such as coreservicesd grew with every client) |
| `PPCX_NO_GLOBALHK=1` | a PowerPC app's Carbon hot keys (RegisterEventHotKey) only while it is in front, not also registered with this Mac |
| `PPCX_NO_FONTSNEW=1` | a file a PowerPC program creates in /Library/Fonts goes to this Mac's folder (as before Dec 9), not the root's copy that PowerPC programs' font server reads |
| `PPCX_CUISCALE=1` | with `PPCX_HIDPI`: CoreUI draws its 1x artwork through the 2x transform (set by the `behistun` script with `PPCX_HIDPI`; without it the 10.6 theme draws no title bars or controls at 2x) |
| `PPCX_DISPLAY_SCALE=n` | assume this display scale (testing Retina windows on a 1x display) |
| `PPCX_NO_UPTIMEFIX=1` | no workaround for games whose millisecond clock stops after 24.8 days of uptime (`PPCX_UPTIMEFIX=1`: on whatever the uptime; `PPCX_UPTIMEFIX_LOG=1`: says when it is on) |
| `PPCX_NO_FONTWATCH=1` | do not check (and restart) a stuck font server at app start (`PPCX_FONTWATCH_LOG=1` logs the check) |
| `PPCX_NO_NSWIN=1` | host guest windows as raw CoreGraphics windows instead of AppKit `NSWindow`s (disables Mission Control participation and window snapping) |
| `PPCX_NO_IOSURFACE=1` | blit `NSWindow` layers via `CGImageCreate` instead of zero-copy row-diff `IOSurface` |
| `PPCX_NO_SNAP=1` | disable drag-to-edge window snapping |
| `PPCX_NO_OSSL=1` | disable the `libssl.0.9.8.dylib` → host `SecureTransport` TLS 1.2/1.3 bridge |
| `PPCX_NO_AB=1` | disable the `AddressBook` C API host bridge |
| `PPCX_NO_SG=1` | disable the QuickTime `SequenceGrabber` → host `AVFoundation` camera bridge |
| `PPCX_NO_SMC=1` | disable the user-space `AppleSMC` IOKit sensor shim |

## ppcx: diagnostics

| Variable | Effect |
|---|---|
| `PPCX_BSLOG=1` | log the bootstrap look_ups and check_ins that failed (`=2`: all of them), without PPCX_TRACE: which services an application looks for that this Mac does not have |
| `PPCX_HOOKMEM=r[+off]:n` | with PPCX_HOOKLOG: n words at the address in argument register r (plus a hex offset) at each logged call |
| `PPCX_HOOKLOG=lib:sym,...` | log calls of those guest functions (arguments, caller, result); the symbol without its leading underscore. With `PPCX_HOOKNORET=1` calls only, for C++ code whose exceptions unwind through them |
| `PPCX_MSGTIME=1` | Mach calls that took over 2 ms (2: all) |
| `PPCX_CLIPTRACE=1` | the clipboard sync |
| SIGUSR2 | `kill -USR2 <pid>` writes every guest thread's PowerPC backtrace (and the GL contexts) to the log |

Crash and hang reports go to `~/Library/Logs/Behistun/Reports/`, each app's output to
`~/Library/Logs/Behistun/<App>.log`.

## Version Cue

`VC_*` variables are read by the Version Cue CS2 helpers: see [VERSION_CUE.md](VERSION_CUE.md).
