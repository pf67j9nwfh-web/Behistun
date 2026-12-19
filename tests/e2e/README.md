# End-to-end tests

These tests use PowerPC apps the way a person does and check what a person would notice:

- **The picture:** black or frozen video, missing drawing, how fast a transition runs.
- **The sound:** silence, music too fast.
- **The pointer:** whether it shows.
- **Menus and dialogs.**
- **Hangs and crashes.**

```
python3 tests/e2e/e2e.py zootycoon2          # one scenario
python3 tests/e2e/e2e.py all                 # every scenario in apps/
E2E_APPENV=PPCX_SNDTRACE=1 python3 tests/e2e/e2e.py zootycoon2   # with environment for the app
```

They take over the mouse and keyboard while they run. The report is written to
`~/Library/Logs/Behistun/E2E/<run>/report.html`. It has every check, screenshots and key frames of the
filmed stretches.

## Parts

- **`e2e.py`**
  - Opens an app the way the user does: its launcher, the app patched in place, or `behistun` for a bare
    bundle.
  - Finds words on screen with OCR and clicks them.
  - Opens menu-bar menus.
  - Films windows, reads the sound the app played, and checks the pointer and the event heartbeat.
  - Writes the report.
- **`probe.m`**
  - Lists windows, captures windows and screen areas with picture statistics, and films a window over time.
  - Sends synthetic input. Modifier keys go down and up as real keys.
  - Reads the pointer's state.
  - Does OCR with Vision. The VM has only the "fast" recognizer, so the picture is enlarged 3x first.
  - Builds on macOS 27 and on Mac OS X 10.6, so the same measurements can be taken on the reference Snow
    Leopard Mac.
- **`audiomatch.c`** measures the speed at which a recording plays a reference sound, such as a game's own
  music file. It compares loudness envelopes at speeds 0.4-2.5.
- **`translator/src/e2e.c`** is what ppcx writes while a test runs. It is active when `PPCX_E2E_DIR` is set,
  or `~/Library/Caches/Behistun/e2e-dir` names a folder.
  - **Event heartbeat:** a hang is a heartbeat that stops moving.
  - **Sound:** per second and per source, the frames played, the level, and the frames the guest supplied
    against its declared rate. It also records a WAV of the first minute.
  - **OpenGL:** frames per second.
- **`apps/NAME.py`** holds one scenario per app: `run(t)`.

## Writing a scenario

```python
def run(t):
    app = t.launch('Kid Pix Deluxe 4')            # waits for its window
    w = app.main()
    t.click_text('OK', win=w, timeout=20)         # OCR
    f = t.film(w, 5, 'bomb')                      # 5 s of the window
    t.check('the bomb animates', f.change_rate() > 5, f)
    t.check('responds', app.responsive(), app.heartbeat())
```

Each reported bug gets a check here before it is fixed, so that it stays fixed. Reference programs for the
Snow Leopard Mac are in `tests/ppc`, for example `qtplay` (a QuickTime movie's clock and frames) and `glrect2`
(rectangle textures in one context after another). Build them there with `gcc -arch ppc`, and keep their
output as `NAME.sl.txt`.
