# helpbook.py BOOK_DIR OUT_DIR: a Mac OS X 10.6 help book as one page for the browser.
# macOS 27 has no Help Viewer, so Behistun opens a PowerPC app's help book in the browser
# (ppcx svc.c, the Help menus). The book's own links are help: URLs that only Help
# Viewer understood ("help:anchor='id' bookID=..."), and Safari asks the user to confirm every local
# page it navigates to. So the book becomes one page, OUT_DIR/book.html: the main page (the one with
# the AppleTitle meta tag, else index.html, else the first) and then every other page, each link to an
# anchor or a page turned into a jump within it. Stylesheets and pictures are copied beside it and
# keep working (a page may load files under its own folder). A book in frames (AppleWorks 6) is left
# as it is. help:topic_list links (index terms: the pages that carry that anchor) go to the page
# when there is one, else to a list of the pages made at the end; with none, the link is dropped.
# Each page also gets an anchor "bhp:<path in the book>" for an app that asks for a page
# (AHGotoPage); the one asked for goes in target.js beside the book. Prints the page to open.
# Runs with Python 2.5 or 2.6 (Behistun's rpython) or 3.
import os, posixpath, re, shutil, sys

HREF = re.compile(r'''(\s(?:href|src)\s*=\s*)(["'])(.*?)\2''', re.I | re.S)
HELP = re.compile(r'''help:(anchor|topic_list)=['"]?([^'"\s&]*)''', re.I)
OTHER = re.compile(r'''\sOther=([^'"]*)''', re.I)
TITLE = re.compile(r'<title[^>]*>(.*?)</title>', re.I | re.S)
NAME = re.compile(r'''<a\s+name\s*=\s*["']([^"']+)["']''', re.I)

def read(p):
    return open(p, 'rb').read().decode('latin-1')

def main():
    book, out = sys.argv[1], sys.argv[2]
    pages, anchors, others = [], {}, []
    for root, dirs, files in os.walk(book):
        dirs.sort(); files.sort()
        for f in files:
            rel = os.path.relpath(os.path.join(root, f), book)
            if f.lower().endswith(('.html', '.htm')):
                pages.append(rel)
                for a in NAME.findall(read(os.path.join(root, f))):
                    if rel not in anchors.setdefault(a, []): anchors[a].append(rel)
            else:
                others.append(rel)
    if not pages: return
    main_page = None
    for rel in pages:
        if re.search(r'name\s*=\s*["\']AppleTitle', read(os.path.join(book, rel)), re.I): main_page = rel; break
    if main_page is None: main_page = 'index.html' if 'index.html' in pages else pages[0]
    if re.search(r'<frameset', read(os.path.join(book, main_page)), re.I):
        # an older book in frames (AppleWorks 6) uses plain relative links: the original, as it is
        print(os.path.join(book, main_page)); return
    for rel in others:
        dst = os.path.join(out, rel)
        if not os.path.isdir(os.path.dirname(dst)): os.makedirs(os.path.dirname(dst))
        shutil.copy2(os.path.join(book, rel), dst)
    order = [main_page] + [p for p in pages if p != main_page]
    pid = dict((p, 'bhpage-%d' % i) for i, p in enumerate(order))
    lists = {}                                   # topic -> its term, for the lists made at the end

    def fixer(here):
        def fix(m):
            url = m.group(3)
            h = HELP.match(url)
            if h:
                name, where = h.group(2), anchors.get(h.group(2), [])
                if h.group(1).lower() == 'topic_list' and len(where) > 1:
                    o = OTHER.search(url)
                    lists.setdefault(name, o.group(1).strip() if o else name)
                    return '%s%s#bhlist-%s%s' % (m.group(1), m.group(2), name, m.group(2))
                if where: return '%s%s#%s%s' % (m.group(1), m.group(2), name, m.group(2))
                return '%s%s#%s' % (m.group(1), m.group(2), m.group(2))   # nothing carries it: no Tips
            if re.match(r'^[a-z][a-z0-9+.-]*:|^#|^$', url, re.I): return m.group(0)
            path, frag = (url.split('#', 1) + [''])[:2]
            target = posixpath.normpath(posixpath.join(here, path)) if path else ''
            if target.lower().endswith(('.html', '.htm')) and target in pid:
                return '%s%s#%s%s' % (m.group(1), m.group(2), frag or pid[target], m.group(2))
            return '%s%s%s%s%s' % (m.group(1), m.group(2), target, ('#' + frag) if frag else '', m.group(2))
        return fix

    head = ''
    body = []
    for rel in order:
        data = read(os.path.join(book, rel))
        here = posixpath.dirname(rel.replace(os.sep, '/'))
        if rel == main_page:
            hm = re.search(r'<head[^>]*>(.*?)</head>', data, re.I | re.S)
            head = HREF.sub(fixer(here), hm.group(1)) if hm else ''
        bm = re.search(r'<body[^>]*>(.*?)</body>', data, re.I | re.S)
        content = bm.group(1) if bm else data
        body.append('<div class="bhpage" id="%s"><a name="%s"></a><a name="bhp:%s"></a>%s</div>\n<hr style="margin:3em 0">\n'
                    % (pid[rel], pid[rel], rel.replace(os.sep, '/'), HREF.sub(fixer(here), content)))
    def title(rel):
        t = TITLE.search(read(os.path.join(book, rel)))
        t = re.sub(r'<[^>]+>|\s+', ' ', t.group(1)).strip() if t else ''
        return t or rel
    for name in sorted(lists):
        items = ''.join('<li><a href="#%s">%s</a></li>' % (pid[r], title(r)) for r in anchors[name] if r in pid)
        body.append('<div class="bhpage" id="bhlist-%s"><a name="bhlist-%s"></a><h2>%s</h2><ul>%s</ul></div>\n<hr style="margin:3em 0">\n'
                    % (name, name, lists[name], items))
    if not os.path.isdir(out): os.makedirs(out)
    dst = os.path.join(out, 'book.html')
    # the place an app asked for: Behistun writes it into target.js before opening the book (a file
    # URL's #fragment does not survive /usr/bin/open)
    go = '<script src="target.js"></script><script>if (window.bhTarget) location.hash = window.bhTarget;</script>\n'
    open(os.path.join(out, 'target.js'), 'wb').write('var bhTarget = "";\n'.encode('ascii'))
    open(dst, 'wb').write(('<html><head>%s</head><body>\n%s%s</body></html>\n' % (head, ''.join(body), go)).encode('latin-1'))
    print(dst)

if __name__ == '__main__':
    main()
