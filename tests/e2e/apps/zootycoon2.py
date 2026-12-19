# Zoo Tycoon 2: the intro films (picture, sound), the menu music (speed against the game's own mainmenu.mp3),
# loading a saved zoo, the pointer and the music in the zoo.
DISC = "Zoo Tycoon 2.toast"   # attached by e2e.py (E2E_DISCDIR, default ~/Desktop) and detached after
import os, subprocess

GAME = '/Applications/Zoo Tycoon 2.app'
MENU_MP3 = GAME + '/Contents/Resources/GameData/sounds/mainmenu.mp3'


def at(w, fx, fy):
    """a point of the game's picture as fractions of the window's content (the title bar is 22 points)"""
    return (w.x + int(w.w * fx), w.y + 22 + int((w.h - 22) * fy))


def run(t, env=None):
    app = t.launch('Zoo Tycoon 2', timeout=90, env=env)
    w = app.main(60)
    t.shot('first window', w)
    f = t.film(w, 40, 'intro', fps=8)
    t.check('intro films show a picture', f.black_ratio < 0.5 and f.change_rate() > 1.0, f)
    a = t.audio(app, 30)
    t.check('intro films have sound', a.rms() > 0.003, a)

    # skip the rest of the intro, "Click To Continue", the main menu
    t.key('esc'); t.wait(3); t.key('esc')
    t.click_text('Continue', win=w, timeout=120)
    w = app.main()
    # (the main menu: "Player Profile" in the game's yellow serif is not always read; any of its words will do)
    t.find_text('^(Profile|Downloads|Credits)', win=w, timeout=40)
    t.wait(6)
    t.shot('main menu', w)
    a = t.audio(app, 5)
    t.check('menu music plays', a.rms() > 0.003, a)
    tempo = a.tempo('au')
    if tempo is not None:
        t.check('menu music: the guest is given audio at its own rate', 0.95 < tempo < 1.05, 'tempo %s' % tempo)
    src = 'snd' if a.rms('snd') > a.rms('au') else 'au'      # (the menu music comes through the Sound Manager)
    wav = [p for p in os.listdir(t.dir) if p.startswith('audio-%d-%s' % (app.pid, src)) and p.endswith('.wav')]
    if wav and os.path.exists(MENU_MP3):
        ref = os.path.join(t.dir, 'ref-mainmenu.wav')
        subprocess.call(['afconvert', MENU_MP3, '-d', 'LEF32@44100', '-f', 'WAVE', ref])
        cap = os.path.join(t.dir, wav[0])
        secs = os.path.getsize(cap) / (44100 * 8.0)
        r = t.audiomatch(ref, cap, max(0, secs - 5.5), 5) if secs > 6 else None
        t.check('menu music plays at the speed of the game\'s mainmenu.mp3', r is not None and 0.97 < r[0] < 1.03 and r[1] > 0.4, r)

    # load the first saved zoo
    for i in range(3):                                 # the folder button (Load Game); the menu may still be moving in
        t.click(*at(w, 0.45, 0.75))
        if t.find_text('Load Game', win=w, timeout=6, quiet=True): break
    else:
        t.find_text('Load Game', win=w, timeout=1)
    zoo = t.click_text('^(Forest|Alpine|.*Zoo$)', win=w, timeout=10)   # a saved zoo in the list
    t.wait(1)
    t.click(*at(w, 0.665, 0.60))                      # the green tick
    t.wait(30)
    w = app.main()
    t.shot('in the zoo', w)
    t.move(*at(w, 0.5, 0.5)); t.wait(1); t.move(*at(w, 0.55, 0.45)); t.wait(1)
    vis, h = t.cursor()
    t.check('the pointer shows in the zoo', vis and h != '0000000000000000', 'visible %s, image %s' % (vis, h))
    t.shot('pointer in the zoo', rect=(w.x + w.w // 2 - 200, w.y + w.h // 2 - 200, 400, 400))
    t.wait(8)
    a = t.audio(app, 6)
    t.check('the zoo has sound', a.rms() > 0.002, a)
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
