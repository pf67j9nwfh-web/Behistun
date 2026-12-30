# py25compat/json.py - what Behistun's tools use of Python 2.6's json, for Leopard's 2.5
# (rpython puts this folder on PYTHONPATH then)
import re


class _Json(object):
    _tok = re.compile(r'\s*(?:([{}\[\],:])|"((?:[^"\\]|\\.)*)"|(-?\d[-+.\deE]*)|(true|false|null))', re.S)
    _esc = {"b": u"\b", "f": u"\f", "n": u"\n", "r": u"\r", "t": u"\t"}

    @classmethod
    def loads(cls, s):
        toks = [m.groups() for m in cls._tok.finditer(s)]
        toks.reverse()

        def text(t):
            t = re.sub(r"\\(u[0-9a-fA-F]{4}|.)", lambda m: len(m.group(1)) == 5 and unichr(int(m.group(1)[1:], 16))
                       or cls._esc.get(m.group(1), m.group(1)), t)
            return t

        def value():
            p, st, num, word = toks.pop()
            if st is not None:
                return text(unicode(st))
            if num:
                return re.search(r"[.eE]", num) and float(num) or int(float(num))
            if word:
                return {"true": True, "false": False, "null": None}[word]
            if p not in ("{", "["):
                raise ValueError(p)
            out, end = p == "{" and ({}, "}") or ([], "]")
            while toks[-1][0] != end:
                v = value()
                if p == "{":
                    if toks.pop()[0] != ":":
                        raise ValueError(":")
                    out[v] = value()
                else:
                    out.append(v)
                if toks[-1][0] == ",":
                    toks.pop()
            toks.pop()
            return out
        return value()

    @classmethod
    def dumps(cls, v):
        if v is None or v is True or v is False:
            return {None: "null", True: "true", False: "false"}[v]
        if isinstance(v, dict):
            return "{" + ", ".join([cls.dumps(k) + ": " + cls.dumps(x) for k, x in v.items()]) + "}"
        if isinstance(v, (list, tuple)):
            return "[" + ", ".join([cls.dumps(x) for x in v]) + "]"
        if isinstance(v, basestring):
            return '"' + "".join([(c in u'"\\' and "\\" + str(c)) or (32 <= ord(c) < 127 and str(c)) or "\\u%04x" % ord(c)
                                  for c in unicode(v)]) + '"'
        return repr(v)

    @classmethod
    def load(cls, f):
        return cls.loads(f.read().decode("utf-8"))

    @classmethod
    def dump(cls, v, f):
        f.write(cls.dumps(v))


loads, dumps, load, dump = _Json.loads, _Json.dumps, _Json.load, _Json.dump
