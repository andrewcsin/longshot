"""The hook site tables (host/game/sites.toml, host/game/sites/<build id>/locations.toml, host/game/sites.def) as the
site tests read them, and the checks a feature's hook sites (docs/dev/reference/hooks.md) make of them, game-free.
Standard library only. The builder's own reader and its every rule of the format are builder/crates/sites; here a site
is only what a check needs of it: its name, form and place. Its hook as the lifted code runs it is tests/sitehooks.py's
(the real lowering, through longshot-builder dev site-hooks).

    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from sitecheck import site, callback

load(build): the build's sites (definitions joined with its locations, in the definitions' order), None for a build
with no table; host_sites(), engine_sites(), engine_callback(ident), host_values(): host/game/sites.def's lines.
site(name, function, at, offset=None, can_return=False): the supported build's site of that name, at that place and of
that form, with its host slot (host/game/sites.def); the Site. callback(marker, source="host/oot_sites.c"): the C of a
callback of that host file, from its marker to its closing brace, after the file's block of the build's address names.
slot(x, on=1): C defining the site's flag (on or off) and its slot, holding the engine's callback host/game/sites.def
names for it (a fixture defines or cuts the callback before it); engine_fn(x): that callback's name. hooked(x, marker):
the callback cut at marker with its flag and slot, and the site's hook (sitehooks.line).

A failed check stops with SystemExit("FAIL: ...").
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sitehooks  # noqa: E402
import sitetable as hooks  # noqa: E402,F401  (the site tests not yet on sitehooks)
from srccut import block, between  # noqa: E402

BUILD = sitehooks.BUILD   # (the supported dump's build: the one table)
GAME = ROOT / "host" / "game" / "sites"   # (each build's folder: its locations.toml)
DEFS = ROOT / "host" / "game" / "sites.toml"   # (each site's definition: the same for every build)
SITES_DEF = ROOT / "host" / "game" / "sites.def"   # (the host's flag and slot for each site)
TABLE = "locations.toml"

__all__ = ["BUILD", "ROOT", "check", "site", "callback", "slot", "engine_fn", "hooked", "load", "host_sites",
           "engine_sites", "engine_callback", "host_values", "ident", "Site"]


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
    return Path(game) / build_id / TABLE


def load(build_id, game=GAME, defs=DEFS):
    """The build's sites, in the definitions' order (the order of several hooks at one instruction); None when the
    repository has no locations for it. A required site the build does not locate, or a location of no site, raises
    ValueError"""
    build_id = (build_id or "").lower()[:40]
    path = table_path(build_id, game)
    if not build_id or not path.is_file():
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


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def site(name, function, at="entry", offset=None, can_return=False):
    x = {s.name: s for s in load(BUILD)}.get(name)
    check(x is not None, "the table has no site %s" % name)
    check((x.function, x.at) == (function, at), "%s is not at %s's %s (%s, %s)" % (name, function, at, x.function, x.at))
    check(offset is None or x.offset == offset, "%s is not at %s+%#x" % (name, function, offset or 0))
    check(bool(x.can_return) == bool(can_return), "%s %s return from the function" % (name, "cannot" if can_return else "can"))
    if not x.rule:
        check(host_sites().get(x.ident) == name, "host/game/sites.def has no HOS_SITE line for %s" % name)
    return x


ADDRESSES = ("/* ---- build e0f3ccfa's addresses", "/* ---- end of the build's addresses")


def callback(marker, source="host/oot_sites.c"):
    """the callback's C, after the build's address names it may use (each cut repeats them: a macro defined the same twice is
    one). source: the host file it is in (host/oot_wide_sites.c for widescreen's)"""
    text = (ROOT / source).read_text(encoding="utf-8")
    return between(text, *ADDRESSES) + block(text, marker)


def engine_fn(x):
    fn = engine_callback(x.ident)
    check(fn is not None, "host/game/sites.def has no HOS_SITE_ENGINE line for %s" % x.name)
    return fn


def slot(x, on=1):
    return ("volatile uint8_t hos_site_on_%s = %d;\nint (*volatile hos_site_fn_%s)(Ctx *) = %s;\n"
            % (x.ident, on, x.ident, engine_fn(x)))


def hooked(x, marker):
    """(the C a fixture puts at file scope before the hooked code: the site's callback, cut from host/oot_sites.c at marker,
    and its flag (on) and slot; the hook's line at the site, as the lifted code runs it: sitehooks.line)"""
    return ("#ifndef A64_NOESC\n#define A64_NOESC\n#endif\n" + callback(marker) + "\n" + slot(x), sitehooks.line(x))
