"""(longshot) The hook compiler, nx2/hooks.py, game-free: the site table's format, the signature resolver and what a site
compiles to.

  - parse: a valid table; each kind of mistake (an unknown key, a missing or repeated name, a bad `when`, word, mask,
    `at`, address or thread, a signature with no word to match) refused with the site named;
  - resolve, over made-up code: a signature that matches exactly once gives the site's address (`at` counted); none, two,
    an address that disagrees, or another module stop it, every bad site named at once; a masked word matches only where
    its bits do; a match must be word-aligned;
  - install: an "after" site's C goes into Lifter.after (joined to C already there), an "entry" site's line into
    Lifter.site_entries, and an entry site where no function starts stops the lift; a build with no table gets no sites;
  - emitted through the lift's own emitter (nx2/emit.py, nx2/lift_fixes.py, nx2/guest_locals.py installed as nx2/lift.py
    installs them), a made-up function with an entry site and an after site: with local registers on, the entry line comes
    after the locals are loaded and reads them all again after a call that lets the function go on; the after site's C
    follows its instruction; with no sites the function is written as before;
  - every table in nx2/sites/ is valid.

    python -I -B tests/test_hook_sites.py
"""
import collections
import os
import struct
import sys
import tempfile
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
for d in (os.path.join(KIT, "lift"), os.path.join(KIT, "tools"), os.path.join(KIT, "hos"), os.path.join(ROOT, "nx2")):
    sys.path.insert(0, d)
for name in ("A64_FASTFP", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_KEEP_FLAGS", "A64_MARK_FRAME", "A64_HOT_FUNCS",
             "A64_LOCAL_FUNCS"):
    os.environ.pop(name, None)
import hooks  # noqa: E402


def fail(msg):
    raise SystemExit("hook sites: " + msg)


def refused(table, expect):
    try:
        hooks.parse(table, "t")
    except hooks.SiteError as e:
        if expect not in str(e):
            fail("a bad table was refused, but not for %r: %s" % (expect, e))
        return
    fail("a bad table was taken (expected: %s): %s" % (expect, table))


def site(**kw):
    s = {"name": "textSpeed", "when": "after", "signature": ["79400269/ffc003ff", "34000009"]}
    s.update(kw)
    return {"site": [s]}


def check_parse():
    (s,) = hooks.parse(site(at=1, address="0x80b1e1b8", thread="worker", note="n"), "t")
    if (s.name, s.when, s.at, s.address, s.thread, s.module) != ("textSpeed", "after", 1, 0x80b1e1b8, "worker", "main"):
        fail("a valid site read wrong: %r" % vars(s))
    if s.words != [(0x79400269, 0xffc003ff), (0x34000009, 0xffffffff)]:
        fail("the signature's words read wrong: %r" % s.words)
    if hooks.parse({}, "t") != [] or hooks.parse_word("*") != (0, 0):
        fail("an empty table or a * word read wrong")
    refused({"sites": []}, "unknown top-level keys")
    refused(site(where="x"), "unknown keys ['where']")
    refused({"site": [{"when": "after", "signature": ["d503201f"]}]}, "no name")
    refused({"site": [site()["site"][0], site()["site"][0]]}, "named twice")
    refused(site(name="1st"), "name '1st'")
    refused(site(when="before"), "when = 'before'")
    refused(site(signature=["d503201"]), "8 hex digits")
    refused(site(signature=["d503201f/0000ffff"]), "bits the mask leaves out")
    refused(site(signature=["*", "*"]), "no word to match")
    refused(site(signature=[]), "a list of words")
    refused(site(at=2), "at = 2")
    refused(site(at=True), "at = True")
    refused(site(address="80b1e1b8g"), "address")
    refused(site(address=0x80b1e1b8), "address")
    refused(site(thread="main"), "thread = 'main'")
    print("ok   parse: a valid table read; 16 kinds of mistake refused, each named")


BASE = 0x80000000
CODE = [0xd503201f, 0x79400269, 0x34000009, 0xd65f03c0,   # (nop; ldrh w9, [x19, #0]; cbz w9; ret)
        0x79400a6a, 0x3400000a, 0xd503201f, 0xd503201f]   # (ldrh w10, [x19, #4]; cbz w10; nop; nop)


def code_bytes(words, pad=b""):
    return pad + b"".join(struct.pack("<I", w) for w in words)


def resolve_one(signature, at=0, address=None, module="main", modules=None):
    (s,) = hooks.parse(site(signature=signature, at=at, **({"address": address} if address else {}), module=module), "t")
    hooks.resolve([s], modules or {"main": (BASE, code_bytes(CODE))})
    return s.pc


def check_resolve():
    if resolve_one(["79400269", "34000009"], at=1) != BASE + 8:
        fail("an exact signature did not resolve to its word")
    if resolve_one(["79400269/ffc003ff", "*", "d65f03c0"]) != BASE + 4:
        fail("a masked signature with a * did not resolve")
    if resolve_one(["79400269/ffc003ff", "*", "d65f03c0"], address="0x80000004") != BASE + 4:
        fail("an address that agrees was refused")
    for sig, address, module, expect in ((["79400000/ffc00000"], None, "main", "matches 2 places"),   # (both ldrh)
                                         (["aaaaaaaa"], None, "main", "matches 0 places"),
                                         (["79400269"], "0x80000008", "main", "its address says 0x80000008"),
                                         (["79400269"], None, "sdk", "no module sdk"),
                                         (["d65f03c0"], None, "main", "never falls through")):   # (after a ret)
        try:
            resolve_one(sig, address=address, module=module)
        except hooks.SiteError as e:
            if expect not in str(e):
                fail("a bad site stopped, but not for %r: %s" % (expect, e))
            continue
        fail("a bad site resolved (expected: %s)" % expect)
    # (a match two bytes off a word boundary is not a match: the words shifted by 2 bytes, at an aligned base)
    if hooks.matches(code_bytes(CODE, b"\0\0"), BASE, [(0x79400269, 0xffffffff)]):
        fail("an unaligned match was taken")
    # (overlapping matches are all found: four nops in a row hold three of "nop, nop")
    if hooks.matches(code_bytes([0xd503201f] * 4), BASE, [(0xd503201f, 0xffffffff)] * 2) != [BASE, BASE + 4, BASE + 8]:
        fail("overlapping matches were missed")
    # (every bad site named at once)
    sites = hooks.parse({"site": [dict(site()["site"][0], name="a", signature=["aaaaaaaa"]),
                                  dict(site()["site"][0], name="b", signature=["bbbbbbbb"])]}, "t")
    try:
        hooks.resolve(sites, {"main": (BASE, code_bytes(CODE))})
    except hooks.SiteError as e:
        if "a: " not in str(e) or "b: " not in str(e):
            fail("not every site that does not resolve is named: %s" % e)
    else:
        fail("two sites that match nowhere resolved")
    print("ok   resolve: exactly once found (masks, *, at, address); none, two, a wrong address or module stop it")


class FakeImage:
    def __init__(self, words, entries):
        self.code = [(BASE, BASE + 4 * len(words), "main")]
        self._bytes = code_bytes(words)
        self.entries = set(entries)

    def read(self, a, n):
        return self._bytes[a - BASE:a - BASE + n]


def fake_lifter():
    import a64_lift
    L = object.__new__(a64_lift.Lifter)
    L.names, L.plt, L.no_local, L.after, L.jt, L.devirt = {}, {}, set(), {}, {}, {}
    L.comments, L.setjmp_owner = False, {}
    L.stats, L.unhandled, L.ijump = collections.Counter(), collections.Counter(), collections.Counter()
    return L


def with_table(text, fn):
    """fn() with nx2/sites/ replaced by a folder holding text as build "b1"'s table"""
    old = hooks.SITES_DIR
    with tempfile.TemporaryDirectory(prefix="hook-sites-") as d:
        with open(os.path.join(d, "b1.toml"), "w", encoding="utf-8") as f:
            f.write(text)
        hooks.SITES_DIR = d
        try:
            return fn()
        finally:
            hooks.SITES_DIR = old


TABLE = """
[[site]]
name = "speed"
when = "after"
signature = ["79400269", "34000009"]
at = 1

[[site]]
name = "start"
when = "entry"
signature = ["d503201f", "79400269"]
"""


def check_install():
    L = fake_lifter()
    L.after[BASE + 8] = "/* spliced before */"
    sites = with_table(TABLE, lambda: hooks.install(L, FakeImage(CODE, {BASE}), "b1"))
    if [(s.name, s.pc) for s in sites] != [("speed", BASE + 8), ("start", BASE)]:
        fail("install resolved %r" % sites)
    after = L.after[BASE + 8].split("\n")
    if after[0] != "/* spliced before */" or "hos_sites[0]" not in after[1] or "hos_site_call(c, 0u)" not in after[1]:
        fail("the after site's C is not joined after what was spliced there: %r" % L.after[BASE + 8])
    if set(L.site_entries) != {BASE} or "hos_sites[1]" not in L.site_entries[BASE]:
        fail("the entry site's line is not in Lifter.site_entries: %r" % L.site_entries)
    try:
        with_table(TABLE, lambda: hooks.install(fake_lifter(), FakeImage(CODE, set()), "b1"))
    except SystemExit as e:
        if "where no function starts" not in str(e):
            fail("an entry site off a function's start stopped for another reason: %s" % e)
    else:
        fail("an entry site where no function starts was put in")
    try:
        with_table(TABLE.replace('"d503201f", ', '"aaaaaaaa", '), lambda: hooks.install(fake_lifter(), FakeImage(CODE, {BASE}), "b1"))
    except SystemExit as e:
        if "start: its signature matches 0 places" not in str(e):
            fail("a site matching nowhere stopped the lift for another reason: %s" % e)
    else:
        fail("a site matching nowhere did not stop the lift")
    L = fake_lifter()
    if with_table(TABLE, lambda: hooks.install(L, FakeImage(CODE, {BASE}), "other")) != [] or L.after or L.site_entries:
        fail("a build with no table got sites")
    L = fake_lifter()
    L.site_entries = {BASE: hooks.site_head(hooks.Site(0, "s", "entry", [], 0, "main", None, "serial", ""))}
    if hooks.RELOAD not in hooks.entry_head(L, BASE):
        fail("an entry site's line has no reload mark")
    L.plt = {BASE: (BASE + 0x40, BASE + 0x80)}
    if "\x01" in hooks.entry_head(L, BASE):   # (a PLT stub's head lines go into its finished text: a mark would stay raw)
        fail("a PLT stub's entry line keeps a context mark")
    import chunks
    if "site_entries" not in chunks.EMIT_TABLES or "after" not in chunks.EMIT_TABLES:
        fail("nx2/chunks.py's EMIT_TABLES lacks site_entries or after: the emit's new processes would write no sites")
    print("ok   install: after sites into Lifter.after (joined), entry sites into site_entries; bad ones stop the lift")


E = BASE + 0x100   # (a made-up function: x0 += 1; ldrh w9, [x19]; cbz w9; x0 += 1; ret)


def emit_function(local, sites):
    """the made-up function's C, written by the lift's emitter with local registers or without, with or without sites"""
    import a64_lift
    import emit
    import guest_locals
    import lift_fixes
    lift_fixes.install()
    guest_locals.install()
    hooks.install_emit()
    os.environ["A64_LOCAL_REGS"] = "6" if local else "0"
    os.environ["A64_LOCAL_FLAGS"] = "0"
    os.environ["A64_KEEP_FLAGS"] = "1"
    L = fake_lifter()
    L.entries = {E}
    body = {E: (("op",), 0x91000400), E + 4: (("op",), 0x79400269), E + 8: (("cbz", E + 16, 9, 0, 0), 0x34000049),
            E + 12: (("op",), 0x91000400), E + 16: (("ret",), 0xd65f03c0)}
    texts = {0x91000400: ("c->x[0] = c->x[0] + 1;", 0), 0x79400269: ("c->x[9]=recomp_load16(c,c->x[19] + 0);", 0)}
    L.funcs = {E: (body, {E + 16})}
    L.site_entries = {}
    if "entry" in sites:
        L.site_entries[E] = hooks.site_head(hooks.Site(1, "start", "entry", [], 0, "main", None, "serial", ""))
    if "after" in sites:
        L.after[E + 8] = hooks.site_call(hooks.Site(0, "speed", "after", [], 0, "main", None, "serial", ""))
    guest_locals.keep_spliced(L)   # (as nx2/lift.py: a function with C spliced in keeps the context)
    text, _ = a64_lift.Lifter.emit_function(L, E, texts)
    assert emit.emit is a64_lift.Lifter.emit_function
    return text


def check_emitted():
    for local in (True, False):
        lines = [ln.strip() for ln in emit_function(local, ("entry",)).split("\n")]
        entry = next((i for i, ln in enumerate(lines) if "hos_sites[1]" in ln), None)
        if entry is None or any("\x01" in ln for ln in lines):
            fail("local=%s: the entry site's C is missing, or a context mark was left:\n%s" % (local, "\n".join(lines)))
        if local:
            decl = next(i for i, ln in enumerate(lines) if ln.startswith("uint64_t x") and "= c->x[" in ln)
            if not decl < entry:
                fail("the entry site's line comes before the locals are loaded:\n%s" % "\n".join(lines[:entry + 2]))
            reload = lines[entry].split("return;", 1)[1]
            if "x0_ = c->x[0];" not in reload or "x19_ = c->x[19];" not in reload:
                fail("the entry site does not read the locals again after a call that goes on: %s" % lines[entry])
        elif "x0_" in lines[entry]:
            fail("without locals the entry site reads locals")
    for local in (True, False):
        lines = [ln.strip() for ln in emit_function(local, ("entry", "after")).split("\n")]
        after = next((i for i, ln in enumerate(lines) if "hos_sites[0]" in ln), None)
        cbz = next(i for i, ln in enumerate(lines) if "goto L_%08x" % (E + 16) in ln and ln.startswith("if"))
        if after != cbz + 1:
            fail("local=%s: the after site's C does not follow its instruction, the cbz's fall-through:\n%s"
                 % (local, "\n".join(lines)))
        if any(ln.startswith("uint64_t x") for ln in lines):
            fail("local=%s: a function with an after site has locals: its handler would read a stale context" % local)
    for local in (True, False):
        if "hos_site" in emit_function(local, ()):
            fail("a function with no sites has site code")
    print("ok   emitted: the entry line after the locals' loads, reading them again; the after C right after its instruction")


def check_tables():
    names = [f for f in os.listdir(hooks.SITES_DIR) if f.endswith(".toml")]
    if not names:
        fail("nx2/sites/ has no table")
    for f in names:
        build = f[:-5]
        if len(build) != 40 or build.lower() != build or any(ch not in "0123456789abcdef" for ch in build):
            fail("nx2/sites/%s: not named by a build id (40 lower-case hex digits)" % f)
        with open(os.path.join(hooks.SITES_DIR, f), "rb") as fh:
            try:
                hooks.parse(tomllib.load(fh), f)
            except (hooks.SiteError, tomllib.TOMLDecodeError) as e:
                fail("nx2/sites/%s: %s" % (f, e))
    print("ok   nx2/sites/: %d table(s), each valid" % len(names))


def main():
    check_parse()
    check_resolve()
    check_install()
    check_emitted()
    check_tables()
    print("PASS: hook sites: the table, the resolver and what a site compiles to")


if __name__ == "__main__":
    main()
