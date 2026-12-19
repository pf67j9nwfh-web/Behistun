# SimCity 4 Rush Hour: the intro films (EA, Aspyr, the SimCity 4 intro), the music, a city's 3D (traffic).
DISC = "SC4.iso"   # attached by e2e.py (E2E_DISCDIR, default ~/Desktop) and detached after
import glob, os, re

def player_audio(t, app, secs):
    """the music is played by APlayer, a helper process of its own (its audio-PID.tsv): SimCity 4 sends it Apple
    Events ('POpn' a file, 'PPly'); the game's own sound is its effects and the films"""
    class P(object): pass
    for p in glob.glob(os.path.join(t.dir, 'audio-*.tsv')):
        pid = int(re.search(r'audio-(\d+)\.tsv', p).group(1))
        if pid != app.pid:
            o = P(); o.pid = pid; return t.audio(o, secs)
    return None

def run(t):
    app = t.launch('SimCity 4 Rush Hour', timeout=120, wait_window=False)
    d = app.main(90, min_w=100, min_h=80)
    t.shot('first window (preferences)', d)
    if d.w < 900:                                     # its Preferences dialog: accept it
        t.activate(app); t.key('ret'); t.wait(3)
    w = app.main(90, min_w=600, min_h=400)
    t.shot('first window', w)
    f = t.film(w, 30, 'intro', fps=8)
    # (about half of the 30 s is black between and around the logo films when they play: 49-52% seen)
    t.check('intro films show a picture', f.black_ratio < 0.7 and f.change_rate() > 1.0, f)
    a = t.audio(app, 25)
    t.check('intro films have sound', a.rms() > 0.003, a)
    t.wait(20)
    w = app.main()
    t.shot('after the intro', w)
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
    # past the loading screen to the region (the map of cities)
    for i in range(12):
        t.wait(10)
        w = app.main()
        s = t.stats(w)
        t.log('after %ds: %r' % (10 * i + 10, s))
        if s['black'] < 40: t.wait(5); break
    t.shot('region', w)
    t.wait(5)
    a = player_audio(t, app, 10)
    t.check('region music plays (APlayer)', a is not None and a.rms() > 0.003, a)
    # into a city with traffic: the Big City Tutorial
    c = t.find_text('Big City', win=w, timeout=10)
    t.click(*c.center); t.wait(4)
    t.shot('city chosen', w)
    # the city's play button, in the popup that opens beside the name clicked: placed from the popup's subtitle (the
    # mayor's name, "Defacto", which the popup covers on the map). A fixed spot in the window hit another tile when the
    # popup opened elsewhere - "Start New City" - and runs that went on made a new city each time.
    sub = t.find_text('Defacto', win=w, timeout=10)
    t.click(sub.center[0] + 105, sub.center[1] + 137)
    for i in range(18):                              # the city loads
        t.wait(10)
        t.log('city after %ds: %r' % (10 * i + 10, t.stats(app.main())))
        if i >= 5 and t.find_text('Close', win=app.main(), timeout=1, quiet=True): break   # (the first advisor message)
    w = app.main()
    t.shot('city', w)
    a = player_audio(t, app, 10)
    t.check('city music plays (APlayer)', a is not None and a.rms() > 0.003, a)
    for _ in range(3):                                # advisors' messages (the game waits under them)
        cl = t.find_text('^Close$', win=w, timeout=3, quiet=True)
        if not cl: break
        t.click(*cl.center); t.wait(2)
    t.move(w.x + w.w // 2, w.y + w.h // 2)
    for _ in range(12): t.scroll(5); t.wait(0.4)      # zoom in all the way: the wheel, over the map
    t.wait(3)
    t.shot('city zoomed in', w)
    f = t.film(w, 12, 'traffic', fps=8)
    t.check('the city moves (traffic, people)', f.change_rate(0.25) > 1.0, f)
    t.shot('traffic', w)
