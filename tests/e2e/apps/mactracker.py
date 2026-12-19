# Mactracker: its window lists the Apple models (the sidebar's categories and the model list).
def run(t):
    app = t.launch('Mactracker', timeout=60)
    w = app.main(60)
    t.wait(8)
    su = [x for x in app.windows() if 'Update' in x.name]
    if su:                                            # its "a new version is available" panel: Remind Me Later
        t.click_text('Remind', win=su[0], timeout=5); t.wait(1)
    w = app.main()
    t.shot('main window', w)
    words = [tx.text for tx in t.ocr(win=w)]
    t.log('text: %s' % ' | '.join(words[:60]))
    joined = ' '.join(words)
    t.check('the sidebar lists the model categories', any(k in joined for k in ('Desktop', 'Notebook', 'Server', 'iPod', 'Display')), joined[:200])
    t.check('models are listed', any(k in joined for k in ('Mac Pro', 'iMac', 'PowerBook', 'MacBook', 'Power Mac', 'Macintosh')), joined[:200])
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
    # a category, then a model's details
    t.click_text('^(E.?J? ?)?iMac$', win=w, timeout=5)
    t.wait(2)
    t.shot('iMac category', w)
    joined = ' '.join(tx.text for tx in t.ocr(win=w))
    t.check('a category lists its models', 'iMac G' in joined or 'iMac (' in joined or 'iMac Core' in joined, joined[:300])
    m = t.find_text('Bondi', win=w, timeout=5)
    t.log('double-click "%s"' % m.text)
    t.click(*m.center); t.wait(0.8)
    t.click(*m.center, n=2)
    t.wait(3)
    ws = app.windows()
    t.shot('model details', app.main())
    joined = ' '.join(tx.text for w2 in ws for tx in t.ocr(win=w2))
    t.check('a model shows its details', any(k in joined for k in ('Processor', 'Introduced', 'Discontinued', 'Memory', 'RAM')), joined[:300])
