# Screen savers and Dashboard widgets (Behistun Panel)

## Screen savers

macOS's screen saver engine is a 64-bit process, so it cannot load a PowerPC `.saver`.
`tools/install_saver.py` (or Behistun Launcher → *Install*) creates
`~/Library/Screen Savers/<Name> (PowerPC).saver`. This is a small native saver (source:
`src/savers/shim`) with the original saver inside it. When the screen saver starts, the shim
asks a small launch agent (`com.behistun.ppc.saverhelper`; savers run sandboxed and cannot start
programs themselves) to run **Behistun Saver Host** (`src/savers/host`, a PowerPC program) through
Behistun. The host loads the original saver into the translated 10.6 frameworks and shows it full
screen, above the screen saver engine's own window. Its mouse events pass through, so moving the
mouse still ends the screen saver as usual. The host is stopped when the screen saver stops, and
it also exits if its parent goes away.

**Options…** in System Settings opens the PowerPC saver's own options in a window of Behistun Saver Host, since a PowerPC sheet cannot
be part of System Settings. A saver installed before 1.2.0 has to be installed again for this.
`bin/savers/PPCTestSaver.saver` is a small PowerPC saver for trying it out.

```
/Library/Behistun/rpython /Library/Behistun/tools/install_saver.py "/path/to/Some.saver"
/Library/Behistun/rpython /Library/Behistun/tools/install_saver.py "/path/to/Some.saver" --uninstall
```

## Dashboard widgets (Behistun Panel)

**Behistun Panel** (`/Library/Behistun/native/Behistun Panel.app`) brings back a macOS Dashboard-style
host for PowerPC and Universal `.wdgt` Dashboard widgets:

- **Overlay Mode** (Mac OS X Tiger – Snow Leopard style): fullscreen translucent overlay over the desktop
  (`Esc` or clicking the backdrop hides it), with a bottom-left **(+)** Manage Widgets bar.
- **Windowed / Space Mode** (Mac OS X Lion – Mojave style): resizable window with the classic Dashboard
  grid backdrop and native macOS Full Screen support (`Ctrl-Cmd-F` or green zoom button) so it can live in
  its own desktop Space.
- **Widget support**: pure HTML/JS/CSS widgets run in transparent WebViews with the `window.widget` API
  (`preferenceForKey`, `setPreferenceForKey`, `system`, `openURL`, `openApplication`, transitions, and
  `AppleClasses` shims); widgets with PowerPC `.widgetplugin` Cocoa bundles run under the WebKit of
  Snow Leopard, or of Leopard with only the 64-bit subsystem or **App Settings** set so, via `widgethost.py`
  (`tests/panel/widgets.py` tries widgets there without the Panel).
- Open it from **Behistun Launcher › File › Behistun Panel** (`Cmd-Opt-D`), or enable the optional toolbar
  button via **File › Show Behistun Panel Button**.
