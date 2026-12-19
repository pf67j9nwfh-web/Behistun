# The Open window (Microsoft Word's): file icons in the column view's preview keep their transparency (no black
# box around a document icon), the preview stays whole after scrolling, and Macintosh HD keeps its disk icon
# when it is selected.
import os


def run(t):
    app = t.launch('Microsoft Word', timeout=120)
    w = app.main(120, min_w=150, min_h=100)
    t.wait(5)
    t.activate(app)
    t.key('o', 'c')                                    # File > Open
    t.find_text('Enable', timeout=30)                  # the Open window's "Enable:" pop-up
    t.wait(2)
    dlg = max([x for x in app.windows() if 'Open' in x.name] or app.windows(), key=lambda x: x.w * x.h)
    t.shot('open window', dlg)
    # go to a folder with a plain document: Cmd-Shift-G (Go to Folder)
    t.key('g', 'cs')
    t.find_text('the folder', timeout=10); t.wait(0.5)
    # (the e2e folder this scenario runs from - it has README.md and audiomatch.c; jr's checkout path was
    #  missing for other accounts)
    t.type(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))); t.wait(0.5); t.key('ret'); t.wait(2)
    # Word's "Enable:" pop-up starts at All Office Documents, which greys README.md out (it cannot be selected,
    # so no preview): All Documents. (Word keeps the choice: after an earlier run it already shows All Documents.)
    if t.find_text('Office Documents', timeout=10, quiet=True):
        t.click_text('Office Documents', timeout=10); t.wait(1)
        t.click_text('All Documents', timeout=10, exact=True); t.wait(2)
    t.click_text('README', win=dlg, timeout=10)
    t.wait(2)
    t.shot('README selected', dlg)

    # the preview: the document's icon on the column's white, not on a black box
    pv = t.find_text('Preview', win=dlg, timeout=10)
    area = (pv.x - 20, pv.y + 14, 180, 135)
    s0 = t.stats(rect=area)
    t.check('preview icon keeps its transparency', s0['black'] < 2, 'black %.1f%% of the preview' % s0['black'], img=t.shot('preview', rect=area))

    # scrolling the file column and the preview column: the preview stays whole and comes back the same
    cx, cy = t.find_text('audiomatch', win=dlg, timeout=10).center
    t.move(cx, cy)
    for _ in range(6): t.scroll(-3)
    for _ in range(6): t.scroll(3)
    t.move(area[0] + 90, area[1] + 60)
    for _ in range(6): t.scroll(-3)
    for _ in range(6): t.scroll(3)
    t.wait(1)
    s1 = t.stats(rect=area)
    # (the preview column may come back a few points off: the same picture, so the same brightness and colours)
    t.check('preview whole after scrolling', s1['black'] < 2 and abs(s1['luma'] - s0['luma']) < 6 and abs(s1['colors'] - s0['colors']) <= max(8, s0['colors'] // 4),
            'black %.1f%%, luma %.0f -> %.0f, colours %d -> %d' % (s1['black'], s0['luma'], s1['luma'], s0['colors'], s1['colors']), img=t.shot('preview after scrolling', rect=area))
    t.shot('after scrolling', dlg)

    # Macintosh HD keeps its disk icon when selected (it turned into a folder)
    hd = t.find_text('Macintosh HD', win=dlg, timeout=10, exact=True)
    icon = (hd.x - 23, hd.y - 2, 20, 16)   # (inside the row: not the next row's highlight)
    i0 = t.stats(rect=icon); t.shot('HD icon before', rect=icon)
    t.click(*hd.center); t.wait(2)
    t.shot('Macintosh HD selected', dlg)
    t.click(hd.center[0], hd.center[1] + 18); t.wait(2)   # the row below: Macintosh HD 2 (OCR misreads it highlighted)
    i1 = t.stats(rect=icon)
    d = bin(int(i0['hash'], 16) ^ int(i1['hash'], 16)).count('1')
    t.check('Macintosh HD keeps its icon after being selected', d <= 6 and abs(i0['luma'] - i1['luma']) < 12,
            '%d of 64 cells changed, luma %.0f -> %.0f' % (d, i0['luma'], i1['luma']), img=t.shot('HD icon after', rect=icon))
    t.key('esc')
