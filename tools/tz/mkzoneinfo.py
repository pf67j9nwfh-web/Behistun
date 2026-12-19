#!/usr/bin/env python3
"""Build an ICU 4.0 zoneinfo.txt (genrb source) from compiled TZif files.

usage: mkzoneinfo.py TZIFDIR TZDATADIR OLD_ZONEINFO_TXT VERSION > zoneinfo.txt

TZIFDIR    zic -b fat output of the rearguard-format tzdata (no negative DST)
TZDATADIR  tzdata sources (zone.tab, backward and the other region files)
OLD_...    ICU 4.0's own data/misc/zoneinfo.txt; its legacy IDs (ACT, AET,
           SystemV/... etc.) and region lists are carried forward.

ICU 4.0 zone entry (see i18n/olsontz.cpp):
  :array { :intvector {transitions, first = -2^31 carrying the initial type},
           :intvector {raw, dst per type}, :bin {type per transition},
           ["RuleName", :intvector {finalRaw, finalYear}],
           [:intvector {equivalent zone indexes}] }
  link:  :int { index }
Rule:   Name:intvector {sMonth, sDay, sDOW, sTime, sMode,
                        eMonth, eDay, eDOW, eTime, eMode, savings}
"""
import os, re, struct, sys, calendar, datetime

# IDs ICU 4.0 had that tzdata no longer has (solar-time zones, Factory)
RETIRED = {'Etc/Unknown': 'Etc/UTC', 'Factory': 'Etc/UTC'}
for _y in ('87', '88', '89'):
    RETIRED['Asia/Riyadh' + _y] = RETIRED['Mideast/Riyadh' + _y] = 'Asia/Riyadh'
I32MIN, I32MAX = -2**31, 2**31 - 1
LAST_FAT_YEAR = 2037

def read_tzif(path):
    d = open(path, 'rb').read()
    if d[:4] != b'TZif':
        raise ValueError(path)
    ver = d[4]
    def hdr(o):
        return struct.unpack('>6l', d[o + 20:o + 44])
    isutc, isstd, leap, timecnt, typecnt, charcnt = hdr(0)
    o = 44 + timecnt * 5 + typecnt * 6 + charcnt + leap * 8 + isstd + isutc
    if ver < 0x32:
        raise ValueError('v1 only: ' + path)
    isutc, isstd, leap, timecnt, typecnt, charcnt = hdr(o)
    o += 44
    times = list(struct.unpack('>%dq' % timecnt, d[o:o + 8 * timecnt])); o += 8 * timecnt
    idx = list(d[o:o + timecnt]); o += timecnt
    types = []
    for i in range(typecnt):
        ut, dst, ai = struct.unpack('>lBB', d[o:o + 6]); o += 6
        types.append((ut, dst))
    o += charcnt + leap * 12 + isstd + isutc
    footer = d[o:].strip(b'\n').decode()
    return times, idx, types, footer

# ---- POSIX TZ footer -------------------------------------------------
def parse_off(s, i):
    m = re.match(r'([+-]?)(\d+)(?::(\d+))?(?::(\d+))?', s[i:])
    sec = int(m.group(2)) * 3600 + int(m.group(3) or 0) * 60 + int(m.group(4) or 0)
    if m.group(1) == '-':
        sec = -sec
    return sec, i + m.end()

def parse_name(s, i):
    if s[i] == '<':
        j = s.index('>', i)
        return s[i + 1:j], j + 1
    m = re.match(r'[A-Za-z]+', s[i:])
    return m.group(0), i + m.end()

def parse_footer(f):
    """-> (stdoff, None) or (stdoff, (dstoff, (m,w,d,t), (m,w,d,t)))"""
    i = 0
    _, i = parse_name(f, i)
    off, i = parse_off(f, i)
    std = -off
    if i >= len(f):
        return std, None
    _, i = parse_name(f, i)
    dst = std + 3600
    if i < len(f) and f[i] != ',':
        off, i = parse_off(f, i)
        dst = -off
    rules = []
    for part in f[i + 1:].split(','):
        tm = 7200
        if '/' in part:
            part, t = part.split('/')
            tm, _ = parse_off(t, 0)
        m = re.match(r'M(\d+)\.(\d)\.(\d)$', part)
        if not m:
            raise ValueError('unsupported footer rule ' + f)
        rules.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), tm))
    return std, (dst, rules[0], rules[1])

def rule_day(y, m, w, d):
    if w == 5:
        last = calendar.monthrange(y, m)[1]
        dt = datetime.date(y, m, last)
        while (dt.weekday() + 1) % 7 != d:
            dt -= datetime.timedelta(1)
        return dt
    dt = datetime.date(y, m, 1)
    while (dt.weekday() + 1) % 7 != d:
        dt += datetime.timedelta(1)
    return dt + datetime.timedelta(7 * (w - 1))

def epoch(dt):
    return (dt - datetime.date(1970, 1, 1)).days * 86400

def rule_transitions(y, std, dst, r0, r1):
    """[(utc, utoff_after)] for year y, sorted."""
    s = epoch(rule_day(y, *r0[:3])) + r0[3] - std       # wall in std time
    e = epoch(rule_day(y, *r1[:3])) + r1[3] - dst       # wall in dst time
    return sorted([(s, dst), (e, std)])

def icu_rule(std, dst, r0, r1):
    out = []
    for (m, w, d, t), off in ((r0, std), (r1, dst)):
        if w == 5:
            day, dow = -1, d + 1                       # last <dow>
        else:
            day, dow = 1 + 7 * (w - 1), -(d + 1)       # <dow> on or after
        mode = 0
        if not 0 <= t <= 86400:                        # e.g. M3.5.0/-1
            t, mode = t - off, 2                       # express in UTC
            if not 0 <= t <= 86400:
                raise ValueError('rule time out of range')
        out += [m - 1, day, dow, t, mode]
    return out + [dst - std]

# ---- one zone ----------------------------------------------------------
def build_zone(path):
    times, idx, types, footer = read_tzif(path)
    # initial type: RFC 8536 says type 0 applies before the first transition
    trans = [(I32MIN, 0)]
    for t, k in zip(times, idx):
        if t < I32MIN:
            trans[0] = (I32MIN, k)
        elif t <= I32MAX:
            trans.append((t, k))
    if len(trans) > 1 and trans[1][0] == I32MIN:
        trans.pop(0)
    std, rule = parse_footer(footer)
    final = None
    if rule:
        dst, r0, r1 = rule
        # smallest year Y from which every explicit transition is the rule's
        expl = [(t, types[k][0]) for t, k in trans[1:]]
        Y = None
        for y in range(LAST_FAT_YEAR, 1900, -1):
            lo = epoch(datetime.date(y, 1, 1))
            want = []
            for yy in range(y, LAST_FAT_YEAR + 1):
                want += rule_transitions(yy, std, dst, r0, r1)
            hi = epoch(datetime.date(LAST_FAT_YEAR + 1, 1, 1))
            have = [x for x in expl if lo <= x[0] < hi]
            # offset in effect on Jan 1 of y must also be the rule's
            before = [x for x in trans if x[0] < lo]
            cur = types[before[-1][1]][0] if before else None
            rule_jan1 = dst if rule_transitions(y, std, dst, r0, r1)[0][1] == std else std
            if have == want and cur == rule_jan1:
                Y = y
            else:
                break
        if Y is None:
            # e.g. Asia/Gaza: explicit transitions (to 2037) that the
            # footer only approximates; keep them all, no final rule
            sys.stderr.write('no final rule: %s\n' % path)
            rule = None
    if rule:
        lo = epoch(datetime.date(Y, 1, 1))
        trans = [x for x in trans if x[0] < lo]
        final = (icu_rule(std, dst, r0, r1), std, Y)
    # type offsets (raw, dst); save = utoff minus the nearest standard offset
    seq = [types[k] for _, k in trans]
    pairs, tmap = [], []
    for i, (ut, isdst) in enumerate(seq):
        if isdst:
            base = None
            for j in range(i - 1, -1, -1):
                if not seq[j][1]:
                    base = seq[j][0]; break
            if base is None:
                for j in range(i + 1, len(seq)):
                    if not seq[j][1]:
                        base = seq[j][0]; break
            save = ut - base if base is not None and ut != base else 3600
            p = (ut - save, save)
        else:
            p = (ut, 0)
        if p not in pairs:
            pairs.append(p)
        tmap.append(pairs.index(p))
    # drop no-op transitions (same type twice in a row)
    t2, m2 = [], []
    for (t, _), k in zip(trans, tmap):
        if m2 and m2[-1] == k:
            continue
        t2.append(t); m2.append(k)
    return t2, pairs, m2, final

# ---- old ICU file --------------------------------------------------------
def read_old(path):
    txt = open(path, encoding='utf-8', errors='replace').read()
    names, link = [], {}
    for m in re.finditer(r'/\* (\S+) \*/ :(int|array) \{(?: (\d+) \})?', txt):
        names.append(m.group(1))
        if m.group(2) == 'int':
            link[m.group(1)] = int(m.group(3))
    link = {k: names[v] for k, v in link.items()}
    regs = {}
    rb = txt[txt.index(' Regions {'):]
    for m in re.finditer(r'(\w+):intvector \{([^}]*)\}', rb):
        regs[m.group(1)] = [names[int(x)] for x in m.group(2).split(',')]
    return names, link, regs

def main():
    tzif, src, oldf, version = sys.argv[1:5]
    zones = {}
    for root, _, files in os.walk(tzif):
        for f in files:
            p = os.path.join(root, f)
            name = os.path.relpath(p, tzif)
            if os.path.islink(p):
                continue
            zones[name] = p
    links = {}
    for f in ('africa', 'antarctica', 'asia', 'australasia', 'europe',
              'northamerica', 'southamerica', 'etcetera', 'backward'):
        for line in open(os.path.join(src, f), encoding='utf-8'):
            line = line.split('#')[0].split()
            if len(line) >= 3 and line[0] == 'Link':
                links[line[2]] = line[1]
    for k in list(links):
        zones.pop(k, None)          # hard links in zic output are links too
    oldnames, oldlink, oldregs = read_old(oldf)
    missing = []
    for n in oldnames:
        if n in zones or n in links:
            continue
        t = oldlink.get(n, n)
        if t in zones or t in links:
            links[n] = t
        elif n in RETIRED and RETIRED[n] in zones:
            links[n] = RETIRED[n]
        else:
            missing.append(n)
    if missing:
        sys.stderr.write('dropped old IDs: %s\n' % ' '.join(missing))
    def resolve(n):
        seen = 0
        while n in links:
            n = links[n]; seen += 1
            if seen > 10:
                raise ValueError('link loop ' + n)
        return n
    names = sorted(set(zones) | set(links))
    index = {n: i for i, n in enumerate(names)}
    data, rules = {}, {}
    for n in zones:
        t, pairs, tmap, final = build_zone(zones[n])
        rname = None
        if final:
            key = tuple(final[0])
            if key not in rules:
                rules[key] = 'R%03d' % len(rules)
            rname = rules[key]
            final = (final[1], final[2])
        data[n] = (tuple(t), tuple(pairs), tuple(tmap), rname, final)
    groups = {}
    for n in names:
        groups.setdefault(data[resolve(n)], []).append(index[n])
    out = sys.stdout
    out.write('// ICU 4.0 zoneinfo generated by Behistun tools/tz/mkzoneinfo.py\n'
              '// from tzdata %s (rearguard format)\n' % version)
    out.write('zoneinfo:table(nofallback) {\n TZVersion { "%s" }\n Zones:array { \n' % version)
    for i, n in enumerate(names):
        sep = ',' if i else ' '
        if n in links:
            out.write('%s  /* %s */ :int { %d } //Z#%d\n' % (sep, n, index[resolve(n)], i))
            continue
        t, pairs, tmap, rname, final = data[n]
        out.write('%s  /* %s */ :array {\n' % (sep, n))
        out.write('    :intvector { %s }\n' % ', '.join(map(str, t)))
        out.write('    :intvector { %s }\n' % ', '.join('%d, %d' % p for p in pairs))
        out.write('    :bin { "%s" }\n' % ''.join('%02x' % k for k in tmap))
        if rname:
            out.write('    "%s"\n    :intvector { %d, %d }\n' % (rname, final[0], final[1]))
        g = sorted(groups[data[n]])
        if len(g) > 1:
            out.write('    :intvector { %s }\n' % ', '.join(map(str, g)))
        out.write('  } //Z#%d\n' % i)
    out.write(' }\n Names { \n')
    for i in range(0, len(names), 3):
        chunk = names[i:i + 3]
        out.write('    %s%s // %d\n' % (',' if i else ' ', ','.join('"%s"' % x for x in chunk), i))
    out.write(' }\n Rules { \n')
    for key, rn in sorted(rules.items(), key=lambda kv: kv[1]):
        out.write('  %s:intvector { %s }\n' % (rn, ', '.join(map(str, key))))
    out.write(' }\n Regions { \n')
    regs = {}
    for cc, lst in oldregs.items():
        if cc == 'Default':
            continue
        regs[cc] = [x for x in lst if x in index]
    for line in open(os.path.join(src, 'zone.tab'), encoding='utf-8'):
        if line.startswith('#'):
            continue
        f = line.rstrip('\n').split('\t')
        for cc in f[0].split(','):
            regs.setdefault(cc, [])
            if f[2] not in regs[cc]:
                regs[cc].append(f[2])
    used = set(x for lst in regs.values() for x in lst)
    regs['Default'] = [n for n in names if n not in used]
    for cc in ['Default'] + sorted(k for k in regs if k != 'Default'):
        out.write('  %s:intvector { %s }\n' % (cc, ', '.join(str(index[x]) for x in sorted(regs[cc], key=index.get))))
    out.write(' }\n}\n')
    sys.stderr.write('%d names, %d zones, %d links, %d rules\n' % (len(names), len(zones), len(links), len(rules)))

main()
