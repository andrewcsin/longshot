"""The hook site tables (host/game/sites.toml, host/game/sites/<build id>/locations.toml, host/game/sites.def) as the
checks of the host's callbacks read them, game-free and standard library only. The builder's own reader and its every
rule of the format are builder/crates/sites (docs/dev/reference/hooks.md); here a site is only what a check needs of it: its
name, form and place, and the C a fake game calls its callback with, as the lifted code does at that point.

    sys.path.insert(0, str(ROOT / "tests"))
    import sitetable as hooks

load(build): the build's sites (definitions joined with its locations, in the definitions' order), None for a build
with no table. line(site): the C of the site's hook in a fake game's function (the context is c): its flag tested and
its callback called, as its form asks (can_return: return when it answers non-zero; branch and jump: GOTO, where the
fixture puts the transfer; allow: COND and THEN; replace: the opening of the if whose else is the instruction, closed by
REPLACE_END). A rule: the value's store or load inline, as the lifter writes it.

line() and RULES are the old C contract of each form, written by hand: the Python site tests check the host's callbacks
against it, not against the IR the Rust lifter makes. The lifter's own code for each form is checked by running it,
in builder/crates/lift/src/tests.rs (the_hooks_behave_as_the_old_c_did, more_sites_behave_as_their_contracts_say).
"""
import os
import re
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = os.path.join(ROOT, "host", "game", "sites")   # (each build's folder: its locations.toml)
DEFS = os.path.join(ROOT, "host", "game", "sites.toml")   # (each site's definition: the same for every build)
SITES_DEF = os.path.join(ROOT, "host", "game", "sites.def")   # (the host's flag and slot for each site)
TABLE = "locations.toml"
NAME = re.compile(r"^[a-z][A-Za-z0-9]*(?:\.[a-z][A-Za-z0-9]*)*$")
BUILD = re.compile(r"^[0-9a-f]{40}$")
GOTO = "{goto}"   # (a branch's or a jump's text: where the fixture puts the transfer to the target)
COND = "{cond}"   # (an allow's text: where the fixture puts the branch's own test)
THEN = "{then}"   # (an allow's text: the branch's own block, its transfer to its target)
REPLACE_END = "    } }"   # (closes a replace site's else, after the instruction's own code)
CALLEE = "hos_site_callee"   # (host/game/sites.c: the function a replaced bl calls, for its callback; per thread)

# (a rule's C: the value's C type, the registers its arguments must be in, its text with the value's symbol)
RULES = {
    # out = in * the value, a float's bits; 0: off (the instruction's own result stays)
    "mul_f32": ("uint32_t", {"out": "s", "in": "s"},
                "    { extern volatile uint32_t %(sym)s; const uint32_t _k = %(sym)s; if (_k) { float _x, _m; uint32_t _w; "
                "memcpy(&_x,&c->vreg[%(in)s][0],4); memcpy(&_m,&_k,4); _x *= _m; memcpy(&_w,&_x,4); c->vreg[%(out)s][0] = _w; "
                "c->vreg[%(out)s][1] = 0; } }   /* (rule %(name)s) */"),
    # out *= the value, a float's bits; 0 or 1.0: off
    "scale_f32": ("uint32_t", {"out": "s"},
                  "    { extern volatile uint32_t %(sym)s; const uint32_t _k = %(sym)s; if (_k && _k != 0x3f800000u) { float _x, _m; "
                  "uint32_t _w; memcpy(&_x,&c->vreg[%(out)s][0],4); memcpy(&_m,&_k,4); _x *= _m; memcpy(&_w,&_x,4); "
                  "c->vreg[%(out)s][0] = _w; c->vreg[%(out)s][1] = 0; } }   /* (rule %(name)s) */"),
    # the value = a register (the game tells the host something, as data: a store, no call)
    "note_u64": ("uint64_t", {"what": "x"},
                 "    { extern volatile uint64_t %(sym)s; %(sym)s = c->x[%(what)s]; }   /* (rule %(name)s) */"),
}


WORD = re.compile(r"^(?:(?P<nibbles>[0-9a-f?]{8})|(?P<value>[0-9a-f]{8})/(?P<mask>[0-9a-f]{8}))$")


def parse_signature(text):
    """A signature's text (instruction words as 8 hex digits, ? a masked nibble, value/mask masked bits): ((value, mask),
    ...)"""
    out = []
    for w in text.lower().split():
        m = WORD.match(w)
        if not m:
            raise ValueError("%r is not a signature's word" % w)
        if m.group("nibbles"):
            n = m.group("nibbles")
            out.append((int(n.replace("?", "0"), 16), int("".join("0" if ch == "?" else "f" for ch in n), 16)))
        else:
            out.append((int(m.group("value"), 16), int(m.group("mask"), 16)))
    return tuple(out)


class Anchor:
    """A site's point found by what is there (docs/dev/reference/hooks.md#anchors): kind (words, call, vcall or string),
    words and at (words), target (call, vcall, string), start and end (from and to: a site's name, or an Anchor), ordinal,
    of (with ordinal: how many matches the slice must hold), shift"""
    KINDS = ("words", "call", "vcall", "string")

    def __init__(self, raw):
        self.kind = next(k for k in self.KINDS if k in raw)
        self.words = parse_signature(raw["words"]) if self.kind == "words" else None
        self.at = raw.get("at", 0)
        self.target = None if self.kind == "words" else raw[self.kind]
        self.start, self.end = (raw.get(k) if not isinstance(raw.get(k), dict) else Anchor(raw[k]) for k in ("from", "to"))
        self.ordinal, self.of, self.shift = raw.get("ordinal"), raw.get("of"), raw.get("shift", 0)

    def describe(self):
        return "%s %r%s%s" % (self.kind, self.words if self.kind == "words" else self.target,
                              "" if self.ordinal is None else " (number %d%s)" % (
                                  self.ordinal, "" if self.of is None else " of %d" % self.of),
                              ", %+d instructions" % self.shift if self.shift else "")


def ident(name):
    """A site's C identifier: its name with each dot an underscore (hos_site_on_<ident>, hos_site_fn_<ident>)"""
    return name.replace(".", "_")


class Site:
    """One site of a build: its definition with its location"""
    __slots__ = ("name", "kind", "doc", "function", "at", "offset", "signature", "signature_offset", "shape", "thread",
                 "args", "returns", "module", "vtable", "slot", "can_return", "rule", "value", "to", "guards", "inside",
                 "point", "fingerprint", "require")

    def __init__(self, raw):
        self.name, self.kind, self.doc = raw["name"], raw.get("kind", "code"), raw.get("doc")
        self.function, self.at = raw.get("function"), raw.get("at", "entry")
        self.offset = raw.get("offset", 0 if "point" not in raw else None)
        sig = raw.get("signature")
        self.signature = parse_signature(sig) if sig is not None else None
        self.guards = tuple((g["offset"], parse_signature(g["signature"])) for g in raw.get("guards", ()))
        self.signature_offset = raw.get("signature_offset", 0)
        self.shape, self.thread = raw.get("shape"), raw.get("thread")
        self.args, self.returns, self.module = tuple(raw.get("args", ())), raw.get("returns", "void"), raw.get("module", "main")
        self.vtable, self.slot = raw.get("vtable"), raw.get("slot")
        self.can_return, self.rule, self.value = bool(raw.get("can_return", False)), raw.get("rule"), raw.get("value")
        self.to, self.inside, self.fingerprint = raw.get("to"), raw.get("in"), raw.get("fingerprint")
        self.point = Anchor(raw["point"]) if "point" in raw else None
        self.require = raw.get("require", True)

    @property
    def ident(self):
        return ident(self.name)

    def __repr__(self):
        return "Site(%s)" % self.name


def _sites(path):
    with open(path, "rb") as f:
        return tomllib.load(f).get("site", [])


def definitions(path=DEFS):
    """[raw definition, ...] in the file's order"""
    return _sites(path)


def table_path(build_id, game=GAME):
    return os.path.join(game, build_id, TABLE)


def load(build_id, game=GAME, defs=DEFS):
    """The build's sites, in the definitions' order (the order of several hooks at one instruction); None when the
    repository has no locations for it. A required site the build does not locate, or a location of no site, raises
    ValueError"""
    build_id = (build_id or "").lower()[:40]
    path = table_path(build_id, game)
    if not build_id or not os.path.isfile(path):
        return None
    locs = {r["name"]: r for r in _sites(path)}
    names = [d["name"] for d in definitions(defs)]
    unknown = sorted(set(locs) - set(names))
    if unknown:
        raise ValueError("%s: %s is located but not defined" % (path, unknown[0]))
    out = []
    for d in definitions(defs):
        loc = locs.get(d["name"])
        if loc is None:
            if d.get("require", True):
                raise ValueError("%s: %s is required and not located" % (path, d["name"]))
            continue
        out.append(Site(dict(d, **loc)))
    return out


def site_lines(path=SITES_DEF):
    """[(ident, name, engine callback or None)] of host/game/sites.def's HOS_SITE and HOS_SITE_ENGINE lines, in order:
    the one reader of them"""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    return [(i, n, fn or None) for engine, i, n, fn in
            re.findall(r'^HOS_SITE(_ENGINE)?\((\w+),\s*"([^"]+)"(?:,\s*(\w+))?\)', text, re.M)
            if bool(engine) == bool(fn)]


def host_sites(path=SITES_DEF):
    """{ident: name} of the sites the host gives a flag and a slot (host/game/sites.def's HOS_SITE lines)"""
    return {i: n for i, n, _ in site_lines(path)}


def engine_sites(path=SITES_DEF):
    """The names of the sites the engine's own features own (host/game/sites.def's HOS_SITE_ENGINE lines)"""
    return {n for _, n, fn in site_lines(path) if fn}


def engine_callback(ident, path=SITES_DEF):
    """The engine's callback sites.def names for the site of this identifier, or None"""
    return next((fn for i, _, fn in site_lines(path) if i == ident and fn), None)


def host_values(path=SITES_DEF):
    """{name: (ident, C type, symbol)} of the values the host gives the rules (host/game/sites.def's HOS_VALUE lines)"""
    with open(path, encoding="utf-8") as f:
        return {n: (i, t, sym) for i, n, t, sym in
                re.findall(r'^HOS_VALUE\((\w+),\s*"([^"]+)",\s*(\w+),\s*(\w+)\)', f.read(), re.M)}


CALLBACK = "extern volatile uint8_t hos_site_on_%(i)s; extern int (*volatile hos_site_fn_%(i)s)(Ctx *A64_NOESC);"


def line(s, values=None):
    """The C of a site's hook at its point in a fake game's function (see the docstring). values: host_values()"""
    if s.rule:
        sym = (values or {}).get(s.value, (None, None, "hos_value_" + ident(s.value)))[2]
        named = {a.split(":")[2]: a.split(":")[0][1:] for a in s.args if a.count(":") == 2}
        return RULES[s.rule][2] % dict(named, sym=sym, name=s.name)
    d = CALLBACK % {"i": s.ident}
    i, note = s.ident, "   /* (site %s) */" % s.name
    if s.at in ("branch", "jump"):
        return "    { %s if (hos_site_on_%s && hos_site_fn_%s(c)) { %s } }%s" % (d, i, i, GOTO, note)
    if s.at == "allow":
        return "{ %s if (%s && (!hos_site_on_%s || hos_site_fn_%s(c))) %s }%s" % (d, COND, i, i, THEN, note)
    if s.at == "replace":
        return "    { %s if (hos_site_on_%s) hos_site_fn_%s(c); else {%s" % (d, i, i, note)
    if s.can_return:
        return "    { %s if (hos_site_on_%s && hos_site_fn_%s(c)) return; }%s" % (d, i, i, note)
    return "    { %s if (hos_site_on_%s) hos_site_fn_%s(c); }%s" % (d, i, i, note)


def call_replaced(text, pc, callee=None):
    """A replace site's C (line()) for a call at pc: x30 set to the return address before the callback, as the call would
    set it; for a bl, callee (the function the game calls there, past any PLT stub) in hos_site_callee, so the callback
    calls the game's function by what this build's code calls, never by an address written into the host"""
    tell = "" if callee is None else "%s = 0x%xULL; " % (CALLEE, callee)
    if callee is not None:
        text = text.replace("{ extern ", "{ extern _Thread_local uint64_t %s; extern " % CALLEE, 1)
    return text.replace(") hos_site_fn_", ") { c->x[30] = 0x%xULL; %shos_site_fn_" % (pc + 4, tell), 1).replace(
        "(c); else {", "(c); } else {", 1)


def head_of(e):
    return "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % e


def splice_entry(text, e, hook):
    """text (a fake game's C with f_<e> in it) with hook as the first lines of f_<e>'s body"""
    head = head_of(e)
    at = text.index(head) + len(head)
    return text[:at] + hook + "\n" + text[at:]
