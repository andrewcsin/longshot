"""(longshot) The hook compiler, nx2/hooks.py, game-free: the sites' files, the signature resolver and what a site compiles
to.

  - parse: a valid site's file, and a build's sites numbered in name order; each kind of mistake (an unknown key, a bad
    name, `when`, word, mask, `at` or thread, a signature with no word to match, a build's id, address or function wrong
    or missing, an entry site off its function's start) refused with the site named; a folder's bad files all named at
    once, and names that differ only by case refused;
  - resolve, over made-up code: a signature that matches exactly once gives the site's address (`at` counted); none, two,
    an address that disagrees, or another module stop it, every bad site named at once; a masked word matches only where
    its bits do; a match must be word-aligned;
  - install: an "after" site's C goes into Lifter.site_after (not Lifter.after, whose C makes a function keep the
    context), an "entry" site's line into Lifter.site_entries, and an entry site where no function starts stops the lift; a
    build no site names gets none;
  - emitted through the lift's own emitter (nx2/emit.py, nx2/lift_fixes.py, nx2/guest_locals.py installed as nx2/lift.py
    installs them), a made-up function with an entry site and an after site. **A site keeps its function fast:** the
    function keeps its local registers, and a dormant site touches no register, only its byte. Set, the after site writes
    back exactly the locals changed since the entry before the handler and reads them all again after it; the entry line
    comes after the locals are loaded and reads them again after a call that lets the function go on. The after C follows
    its instruction (after a patch's C spliced there, whose function then keeps the context); each site is counted where it
    is written, and a site written nowhere, or in another function than its file declares, stops the lift; with no
    sites the function is written as before;
  - the emitted function compiled and run (with --cc): dormant, it computes what it did; with a handler, the handler reads
    the registers the function changed and what it writes is what the function goes on with;
  - every site in nx2/sites/ is valid;
  - the host's side, host/hook_sites.c, compiled with the a64_sites.c nx2/hooks.py writes for three made-up sites: a
    feature's handler attached from the build's table before main (one on a site the lift lacks left out), handlers called in the order attached until one says the function
    is done, a site's byte set only while it has a handler, an unknown name and a full site refused.

    python -I -B tests/test_hook_sites.py [--cc gcc]
"""
import collections
import os
import struct
import sys
import tempfile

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


B = "0123456789abcdef0123456789abcdef01234567"   # (a made-up game build)


def entry(**kw):
    e = {"when": "after", "signature": ["79400269/ffc003ff", "34000009"],
         "builds": {B: {"address": "0x80b1e1b8", "function": "0x80b1e140"}}}
    e.update(kw)
    return e


def refused(e, expect, name="textSpeed"):
    try:
        hooks.parse(name, e, "t")
    except hooks.SiteError as err:
        if expect not in str(err):
            fail("a bad site was refused, but not for %r: %s" % (expect, err))
        return
    fail("a bad site was taken (expected: %s): %s" % (expect, e))


def at_build(**place):
    return {B: dict({"address": "0x80b1e1b8", "function": "0x80b1e140"}, **place)}


def in_folder(files, fn):
    """fn(folder) with a folder holding files ({name: text})"""
    with tempfile.TemporaryDirectory(prefix="hook-sites-") as d:
        for name, text in files.items():
            with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                f.write(text)
        return fn(d)


def check_parse():
    d = hooks.parse("textSpeed", entry(at=1, thread="worker", note="n"), "t")
    if (d.name, d.when, d.at, d.thread, d.module, d.builds) != ("textSpeed", "after", 1, "worker", "main",
                                                                 {B: (0x80b1e1b8, 0x80b1e140)}):
        fail("a valid site read wrong: %r" % vars(d))
    if d.words != [(0x79400269, 0xffc003ff), (0x34000009, 0xffffffff)] or hooks.parse_word("*") != (0, 0):
        fail("the signature's words read wrong: %r" % d.words)
    (s,) = hooks.for_build([d], B.upper())
    if (s.index, s.address, s.function) != (0, 0x80b1e1b8, 0x80b1e140) or hooks.for_build([d], "f" * 40):
        fail("a site's place in its build read wrong: %r" % vars(s))
    cases = [
        (entry(where="x"), "unknown keys ['where']"),
        ({"signature": ["d503201f"], "builds": at_build()}, "no when"),
        ({"when": "after", "signature": ["d503201f"]}, "no builds"),
        (entry(when="before"), "when = 'before'"),
        (entry(signature=["d503201"]), "8 hex digits"),
        (entry(signature=["d503201f/0000ffff"]), "bits the mask leaves out"),
        (entry(signature=["*", "*"]), "no word to match"),
        (entry(signature=[]), "a list of words"),
        (entry(at=2), "at = 2"),
        (entry(at=True), "at = True"),
        (entry(thread="main"), "thread = 'main'"),
        (entry(builds={}), "builds: a table per game build"),
        (entry(builds={"e0f3": {"address": "0x80b1e1b8", "function": "0x80b1e140"}}), "40 lower-case hex digits"),
        (entry(builds={B.upper(): {"address": "0x80b1e1b8", "function": "0x80b1e140"}}), "40 lower-case hex digits"),
        (entry(builds=at_build(size=4)), "unknown keys ['size']"),
        (entry(builds={B: {"function": "0x80b1e140"}}), "address: a hex string"),
        (entry(builds=at_build(address=0x80b1e1b8)), "address: a hex string"),
        (entry(builds=at_build(function="80b1e140")), "function: a hex string"),
        (entry(builds=at_build(address="0x80b1e1b9")), "a multiple of 4"),
        (entry(builds=at_build(function="0x80b1e1bc")), "the function starts after the site"),
        (entry(when="entry"), "an entry site is the start of its function"),
    ]
    for e, expect in cases:
        refused(e, expect)
    refused(entry(), "the name '1st'", name="1st")
    # (the folder: a file a site; every bad one named at once; names that differ by case only refused)
    at = lambda a: ('when = "after"\nsignature = ["d503201f"]\n[builds.%s]\naddress = "%#x"\nfunction = "0x80000000"\n'
                    % (B, a))   # noqa: E731
    good, other = at(0x80000004), at(0x80000008)
    got = in_folder({"b.toml": other, "a.toml": good, "notes.txt": "x"}, hooks.catalogue)
    if list(got) != ["a", "b"]:
        fail("the folder's sites read wrong, or not in name order: %r" % list(got))
    elsewhere = good.replace(B, "f" * 40)   # (a site of another build only: not numbered in this one's)
    if [(s.name, s.index) for s in in_folder({"c.toml": other, "a.toml": good, "b.toml": elsewhere},
                                             lambda d: hooks.load(B, d))] != [("a", 0), ("c", 1)]:
        fail("a build's sites are not numbered in name order, among its own")
    try:
        in_folder({"a.toml": good, "b.toml": good}, hooks.catalogue)
    except hooks.SiteError as e:
        if "a and b: the same place" not in str(e):
            fail("two sites at one place were refused for another reason: %s" % e)
    else:
        fail("two sites at one place were taken (their features' order would be an accident)")
    if not in_folder({"a.toml": good, "b.toml": good.replace("after", "entry").replace("0x80000004", "0x80000000")
                      .replace('function = "0x80000000"', 'function = "0x80000000"')}, hooks.catalogue):
        fail("an entry site and an after site at other places refused")
    try:
        hooks.write(tempfile.gettempdir(), [hooks.Site(i, "s%d" % i, "after", [], 0, "main", None, None, "")
                                            for i in range(hooks.SITES_MAX + 1)])
    except SystemExit as e:
        if "more than host/hook_sites.c holds" not in str(e):
            fail("too many sites stopped the lift for another reason: %s" % e)
    else:
        fail("more sites than host/hook_sites.c holds were written: the rest would be dropped without a word")
    if in_folder({"a.toml": good}, lambda d: hooks.load("f" * 40, d)) != []:
        fail("a build no site names got sites")
    try:
        in_folder({"a.toml": good.replace("after", "never"), "b.toml": "when = ", "c.toml": good}, hooks.catalogue)
    except hooks.SiteError as e:
        if not all(x in str(e) for x in ("a.toml: when = 'never'", "b.toml")):
            fail("not every bad file of the folder is named: %s" % e)
    else:
        fail("a folder with bad files was taken")
    # (two names that differ by case only: one file where the file system ignores case, as Windows' does, so the folder
    # is listed as a case-sensitive one would list it)
    real = os.listdir
    try:
        os.listdir = lambda d: ["c.toml", "C.toml"]
        in_folder({"c.toml": good}, hooks.catalogue)
    except hooks.SiteError as e:
        if "but for its case" not in str(e):
            fail("names that differ by case only were refused for another reason: %s" % e)
    else:
        fail("names that differ by case only were taken")
    finally:
        os.listdir = real
    print("ok   parse: a site's file read, its builds numbered in name order; %d kinds of mistake refused, each named"
          % (len(cases) + 4))


BASE = 0x80000000
CODE = [0xd503201f, 0x79400269, 0x34000009, 0xd65f03c0,   # (nop; ldrh w9, [x19, #0]; cbz w9; ret)
        0x79400a6a, 0x3400000a, 0xd503201f, 0xd503201f]   # (ldrh w10, [x19, #4]; cbz w10; nop; nop)


def code_bytes(words, pad=b""):
    return pad + b"".join(struct.pack("<I", w) for w in words)


def made_site(signature, at=0, address=None, module="main", name="textSpeed"):
    """a Site of build B (address: the one its file gives, else none checked)"""
    (s,) = hooks.for_build([hooks.parse(name, entry(signature=signature, at=at, module=module), "t")], B)
    s.address = int(address, 16) if address else None
    return s


def resolve_one(signature, at=0, address=None, module="main", modules=None):
    s = made_site(signature, at, address, module)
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
    for w, never in ((0x14000001, True), (0xD61F0000, True), (0xD65F03C0, True), (0xD65F0FFF, True), (0xD4200000, True),
                     (0x94000001, False), (0xD63F0000, False), (0xD63F0800, False), (0xD73F0800, False), (0xD73F0C00, False),
                     (0x54000000, False)):   # (B, BR, RET, RETAB, BRK; BL, BLR, BLRAAZ, BLRAA, BLRAB, B.EQ)
        if hooks.never_falls(w) != never:
            fail("never_falls(%#010x) is %s: an after site there %s" % (w, not never, "never runs" if never else "does run"))
    if resolve_one(["79400000/ffc00000", "34000009/ff00001f"]) != BASE + 4:   # (no exact word: every aligned place tried)
        fail("a signature of masked words alone did not resolve")
    # (a match two bytes off a word boundary is not a match: the words shifted by 2 bytes, at an aligned base)
    if hooks.matches(code_bytes(CODE, b"\0\0"), BASE, [(0x79400269, 0xffffffff)]):
        fail("an unaligned match was taken")
    # (overlapping matches are all found: four nops in a row hold three of "nop, nop")
    if hooks.matches(code_bytes([0xd503201f] * 4), BASE, [(0xd503201f, 0xffffffff)] * 2) != [BASE, BASE + 4, BASE + 8]:
        fail("overlapping matches were missed")
    # (every bad site named at once)
    sites = [made_site(["aaaaaaaa"], name="a"), made_site(["bbbbbbbb"], name="b")]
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
    L.site_after = {}
    L.comments, L.setjmp_owner = False, {}
    L.stats, L.unhandled, L.ijump = collections.Counter(), collections.Counter(), collections.Counter()
    return L


def with_table(files, fn):
    """fn() with nx2/sites/ replaced by a folder holding files ({name: text})"""
    old = hooks.SITES_DIR
    with tempfile.TemporaryDirectory(prefix="hook-sites-") as d:
        for name, text in files.items():
            with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                f.write(text)
        hooks.SITES_DIR = d
        try:
            return fn()
        finally:
            hooks.SITES_DIR = old


PLACE = '[builds.%s]\naddress = "%s"\nfunction = "0x80000000"\n'
TABLE = {
    "speed.toml": 'when = "after"\nsignature = ["79400269", "34000009"]\nat = 1\n' + PLACE % (B, "0x80000008"),
    "start.toml": 'when = "entry"\nsignature = ["d503201f", "79400269"]\n' + PLACE % (B, "0x80000000"),
}


def check_install():
    L = fake_lifter()
    L.after[BASE + 8] = "/* spliced before */"
    sites = with_table(TABLE, lambda: hooks.install(L, FakeImage(CODE, {BASE}), B))
    if [(s.name, s.pc) for s in sites] != [("speed", BASE + 8), ("start", BASE)]:
        fail("install resolved %r" % sites)
    if L.after[BASE + 8] != "/* spliced before */":
        fail("an after site went into Lifter.after, which makes its function keep the context: %r" % L.after[BASE + 8])
    after = L.site_after.get(BASE + 8, "")
    if ("hos_site_speed" not in after or "hos_site_call(c, hos_site_id_speed)" not in after or hooks.TAIL_HERE not in after
            or hooks.RELOAD_HERE not in after):
        fail("the after site's C is not in Lifter.site_after with its marks: %r" % after)
    if set(L.site_entries) != {BASE} or "hos_site_start" not in L.site_entries[BASE]:
        fail("the entry site's line is not in Lifter.site_entries: %r" % L.site_entries)
    try:
        with_table(TABLE, lambda: hooks.install(fake_lifter(), FakeImage(CODE, set()), B))
    except SystemExit as e:
        if "where no function starts" not in str(e):
            fail("an entry site off a function's start stopped for another reason: %s" % e)
    else:
        fail("an entry site where no function starts was put in")
    try:
        with_table(dict(TABLE, **{"start.toml": TABLE["start.toml"].replace('"d503201f", ', '"aaaaaaaa", ')}),
                   lambda: hooks.install(fake_lifter(), FakeImage(CODE, {BASE}), B))
    except SystemExit as e:
        if "start: its signature matches 0 places" not in str(e):
            fail("a site matching nowhere stopped the lift for another reason: %s" % e)
    else:
        fail("a site matching nowhere did not stop the lift")
    L = fake_lifter()
    if (with_table(TABLE, lambda: hooks.install(L, FakeImage(CODE, {BASE}), "f" * 40)) != [] or L.after or L.site_entries
            or L.site_after):
        fail("a build with no table got sites")
    L = fake_lifter()
    L.site_entries = {BASE: hooks.site_head(hooks.Site(0, "s", "entry", [], 0, "main", None, "serial", ""))}
    if hooks.RELOAD not in hooks.entry_head(L, BASE):
        fail("an entry site's line has no reload mark")
    L.plt = {BASE: (BASE + 0x40, BASE + 0x80)}
    if "\x01" in hooks.entry_head(L, BASE):   # (a PLT stub's head lines go into its finished text: a mark would stay raw)
        fail("a PLT stub's entry line keeps a context mark")
    import chunks
    if not {"site_entries", "site_after"} <= set(chunks.EMIT_TABLES):
        fail("nx2/chunks.py's EMIT_TABLES lacks site_entries or site_after: the emit's new processes would write no sites")
    print("ok   install: after sites into site_after, entry sites into site_entries; bad ones stop the lift")


E = BASE + 0x100   # (a made-up function: x0 += 1; ldrh w9, [x19]; cbz w9; x0 += 1; ret)


class Gatherer:
    """a stand-in for nx2/fastfp.py's run gatherer (nx2/emit.py set_runs): every op joins, a run is written as one region"""
    def begin(self, lifter, e):
        return []

    def joins(self, state, text, dead):
        return True

    def region(self, lifter, state, run):
        return "/* run */ " + " ".join(t for _, t in run) + " /* end */"


def emit_function(local, sites, patch=False, gather=False):
    """the made-up function's C and its lifter, written by the lift's emitter with local registers or without, with or
    without sites; patch: C spliced after the cbz too (Lifter.after, as a patch of the engine's), before the after site"""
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
        L.site_after[E + 8] = hooks.site_call(hooks.Site(0, "speed", "after", [], 0, "main", None, "serial", ""))
    if patch:
        L.after[E + 8] = "/* a patch's C */"
    if "first" in sites:   # (after the first op: x0 changed since the entry, x9 not yet)
        L.site_after[E] = hooks.site_call(hooks.Site(3, "first", "after", [], 0, "main", None, None, ""))
    if "op" in sites:   # (after the ldrh, an op: one the run gatherer would take)
        L.site_after[E + 4] = hooks.site_call(hooks.Site(2, "load", "after", [], 0, "main", None, None, ""))
    guest_locals.keep_spliced(L)   # (as nx2/lift.py: a function with C spliced in keeps the context)
    emit.set_runs(Gatherer() if gather else None)
    try:
        text, _ = a64_lift.Lifter.emit_function(L, E, texts)
    finally:
        emit.set_runs(None)
    assert emit.emit is a64_lift.Lifter.emit_function
    return text, L


def check_emitted():
    for local in (True, False):
        lines = [ln.strip() for ln in emit_function(local, ("entry",))[0].split("\n")]
        entry = next((i for i, ln in enumerate(lines) if "hos_site_start" in ln), None)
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
        text, L = emit_function(local, ("entry", "after"))
        lines = [ln.strip() for ln in text.split("\n")]
        after = next((i for i, ln in enumerate(lines) if "hos_site_speed" in ln), None)
        cbz = next(i for i, ln in enumerate(lines) if "goto L_%08x" % (E + 16) in ln and ln.startswith("if"))
        if after != cbz + 1:
            fail("local=%s: the after site's C does not follow its instruction, the cbz's fall-through:\n%s"
                 % (local, "\n".join(lines)))
        if any("\x01" in ln for ln in lines):
            fail("local=%s: a context mark was left in the written C:\n%s" % (local, "\n".join(lines)))
        if L.stats.get("hook_site speed") != 1 or L.stats.get("hook_site start") != 1:
            fail("local=%s: the sites written were not counted once each: %r" % (local, dict(L.stats)))
        head = next(ln for ln in lines if "hos_site_start" in ln)
        if "hos_site_call(Ctx *A64_NOESC c, unsigned id)" not in lines[after] or "Ctx *A64_NOESC c" not in head:
            fail("local=%s: a site declares hos_site_call without A64_NOESC: the call captures the context in the whole "
                 "function, its dormant path too (a64-kit's a64.h)" % local)
        dormant, _, taken = lines[after].partition("__builtin_expect(hos_site_speed, 0))")
        if not taken or "c->" in dormant or "x0_" in dormant:
            fail("local=%s: a dormant after site touches registers, not only its byte: %s" % (local, lines[after]))
        before, _, behind = taken.partition("hos_site_call(c, hos_site_id_speed)")
        if not local:
            if "x0_" in lines[after]:
                fail("without locals the after site reads locals: %s" % lines[after])
            continue
        if E in L.no_local or not any(ln.startswith("uint64_t x") for ln in lines):
            fail("a function with an after site lost its local registers: a site would slow the code it is in")
        if "c->x[0] = x0_;" not in before or "c->x[9] = x9_;" not in before:
            fail("the after site does not write back the locals changed before it (x0, x9): the handler would read stale "
                 "registers: %s" % lines[after])
        if "c->x[19] = x19_;" in before:
            fail("the after site writes back x19, unchanged since the entry: more than the handler needs: %s" % lines[after])
        if any("x%d_ = c->x[%d];" % (r, r) not in behind for r in (0, 9, 19)):
            fail("the after site does not read every local again after the handler: %s" % lines[after])
    text, L = emit_function(True, ("after",), patch=True)
    lines = [ln.strip() for ln in text.split("\n")]
    at = next((i for i, ln in enumerate(lines) if ln == "/* a patch's C */"), None)
    if at is None or "hos_site_speed" not in lines[at + 1] or E not in L.no_local:
        fail("a patch and an after site on one instruction: not the patch's C, then the site's, in a function kept in the "
             "context:\n%s" % "\n".join(lines))
    text, L = emit_function(True, ("op",), gather=True)
    lines = [ln.strip() for ln in text.split("\n")]
    at = next((i for i, ln in enumerate(lines) if "hos_site_load" in ln), None)
    if (at is None or "/* run */" in lines[at] or not lines[at - 1].startswith("x9_=recomp_load16")
            or "c->x[9] = x9_;" not in lines[at]):
        fail("an after site on an op is not written right after it, outside the run gatherer's runs, with its write-back:"
             "\n%s" % "\n".join(lines))
    # (the marks are the site's own instruction's: after the first op only x0 changed, so x9 is not written back)
    text, _ = emit_function(True, ("first",))
    line = next(ln for ln in text.split("\n") if "hos_site_first" in ln)
    stores = line.partition("hos_site_call(c, ")[0]
    if "c->x[0] = x0_;" not in stores or "c->x[9] = x9_;" in stores:
        fail("an after site's marks are not its own instruction's (x0 written back, x9 not): %s" % line)
    for local in (True, False):
        if "hos_site" in emit_function(local, ())[0]:
            fail("a function with no sites has site code")
    print("ok   emitted: sites keep the function's locals, a dormant one touches only its byte; set, the after site writes back"
          " what changed and reads all again; the entry line after the locals' loads")


def check_written():
    """hooks.check_written: a site written nowhere stops the lift; else a line naming the sites in context-kept functions"""
    import contextlib
    import io
    L = fake_lifter()
    L.funcs = {E: ({E: (("op",), 0), E + 4: (("op",), 0)}, set())}
    s0 = hooks.Site(0, "speed", "after", [], 0, "main", None, None, "")
    s0.pc = E + 4
    s1 = hooks.Site(1, "start", "entry", [], 0, "main", None, None, "")
    s1.pc = E
    L.hook_sites = [s0, s1]
    L.stats["hook_site start"] = 1
    try:
        hooks.check_written(L)
    except SystemExit as e:
        if "speed" not in str(e) or "start" in str(e):
            fail("check_written named the wrong sites: %s" % e)
    else:
        fail("a site written into no function did not stop the lift")
    L.stats["hook_site speed"] = 2   # (code two functions share: written twice)
    s0.function = E + 8   # (its file says another function than the one it is in)
    try:
        hooks.check_written(L)
    except SystemExit as e:
        if "speed: declares the function %#x, which the lift does not start a function at" % (E + 8) not in str(e):
            fail("check_written stopped on a wrong function for another reason: %s" % e)
    else:
        fail("a site in another function than its file says did not stop the lift")
    s0.function = E
    L.funcs[E + 4] = ({E + 4: (("op",), 0)}, set())   # (a piece the lift starts inside E, as at a setjmp's return)
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        hooks.check_written(L)   # (the site is E's: the nearest start below it is the piece's, not E)
    del L.funcs[E + 4]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        hooks.check_written(L)
    if "2 sites written, 2 in functions with locals" not in out.getvalue():
        fail("check_written's line: %r" % out.getvalue())
    L.no_local.add(E)
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        hooks.check_written(L)
    if "0 in functions with locals" not in out.getvalue() or "speed (f_%08x)" % E not in out.getvalue():
        fail("check_written does not name the sites in functions kept in the context: %r" % out.getvalue())
    hooks.check_written(fake_lifter())   # (no sites: nothing to check)
    print("ok   written: a site written nowhere stops the lift; the sites in context-kept functions named")


RUN_FIXTURE = r'''#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; } Ctx;
#define A64_NOESC
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static uint16_t mem[4];
static inline uint64_t recomp_load16(Ctx *c, uint64_t a) { (void)c; return mem[a / 2]; }
#define A64_NOESC
volatile unsigned char hos_site_speed;
const unsigned hos_site_id_speed = 0;
static uint64_t seen0, seen9, seen19;
int hos_site_call(Ctx *c, unsigned id) {   /* the after site, 0: reads what the function computed, changes x0 */
    if (id != 0) return 0;
    seen0 = c->x[0]; seen9 = c->x[9]; seen19 = c->x[19];
    c->x[0] = 100;
    return 0;
}
FUNCTION
int main(void) {
    Ctx c = {0};
    mem[0] = 7;
    c.x[19] = 0;
    f_test(&c);
    CHECK(c.x[0] == 2 && seen0 == 0);   /* dormant: x0 += 1, twice; the handler not called (x9 is scratch: not written back) */
    hos_site_speed = 1;
    c = (Ctx){0};
    f_test(&c);
    CHECK(seen0 == 1 && seen9 == 7 && seen19 == 0);   /* the handler reads what the function wrote */
    CHECK(c.x[0] == 101);   /* and the function goes on with what it wrote */
    mem[0] = 0;
    c = (Ctx){0}; seen0 = 0;
    f_test(&c);
    CHECK(c.x[0] == 1 && seen0 == 0);   /* the cbz taken: the site after its fall-through not run */
    printf("PASS\n");
    return 0;
}
'''


def check_run(cc):
    """the made-up function with its after site, written with locals, compiled and run"""
    import subprocess
    text, _ = emit_function(True, ("after",))
    name = "f_%08x" % E
    text = text.replace(name, "f_test").replace("extern int hos_site_call(Ctx *A64_NOESC c, unsigned id);", "")
    with tempfile.TemporaryDirectory(prefix="hook-sites-run-") as d:
        src, exe = os.path.join(d, "run.c"), os.path.join(d, "run.exe")
        with open(src, "w", encoding="utf-8") as f:
            f.write(RUN_FIXTURE.replace("FUNCTION", text))
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-w", src, "-o", exe], capture_output=True, text=True)
        if r.returncode != 0:
            fail("the emitted function does not compile:\n%s\n%s" % (r.stderr[-1500:], text))
        r = subprocess.run([exe], capture_output=True, text=True)
        if r.returncode != 0:
            fail("the emitted function with its site: %s\n%s" % ((r.stderr or r.stdout).strip(), text))
    print("ok   run: dormant as before; set, the handler reads the function's registers and the function goes on with its own")


def check_tables():
    try:
        sites = hooks.catalogue()
    except hooks.SiteError as e:
        fail(str(e))
    if not sites:
        fail("nx2/sites/ has no site")
    others = [f for f in os.listdir(hooks.SITES_DIR) if not f.endswith(".toml")]
    if others:
        fail("nx2/sites/ holds files that are no site: %s" % others)
    # (a64_sites.c in the lift's order, which numbers the sites, whatever the names' order)
    with tempfile.TemporaryDirectory(prefix="hook-sites-") as d:
        made = [hooks.Site(0, "zeta", "entry", [], 0, "main", None, None, ""),
                hooks.Site(1, "alpha", "after", [], 0, "main", None, None, "")]
        text = open(hooks.write(d, made), encoding="utf-8").read()
    if (text.index('"zeta"') > text.index('"alpha"') or "hos_site_id_zeta = 0u" not in text
            or "hos_site_id_alpha = 1u" not in text or "a64_site_entry[] = {1, 0, 0}" not in text
            or "a64_site_bytes[] = {&hos_site_zeta, &hos_site_alpha, 0}" not in text):
        fail("a64_sites.c does not keep the lift's order of the sites (names, numbers, kinds, bytes):\n%s" % text)
    print("ok   nx2/sites/: %d site(s), each valid; a64_sites.c in the lift's order" % len(sites))


HOST_FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include "hook_sites.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
extern volatile unsigned char *const a64_site_bytes[];   /* (a64_sites.c: nx2/hooks.py write, three made-up sites) */
extern volatile unsigned char hos_site_beta;
static int order[16], n;
static int first(Ctx *c, void *user) { (void)c; order[n++] = 1; return (int)(intptr_t)user; }
static int second(Ctx *c, void *user) { (void)c; (void)user; order[n++] = 2; return 0; }
static int at_start(Ctx *c, void *user) { (void)c; (void)user; order[n++] = 9; return 0; }
const hos_feature_hook hos_feature_hooks[] = {   /* (the build's features.c: nx2/features.py) */
    {"beta", "f", at_start},
    {"delta", "g", at_start},   /* (a site this lift lacks: left out) */
    {0, 0, 0}
};
int main(void) {
    Ctx c;
    CHECK(*a64_site_bytes[1] == 1 && *a64_site_bytes[0] == 0 && *a64_site_bytes[2] == 0);   /* the features', before main */
    CHECK(a64_site_bytes[1] == &hos_site_beta);   /* the byte the lifted code reads */
    CHECK(hos_site_find("gamma") == 2 && hos_site_find("delta") == -1);
    CHECK(hos_site_attach("delta", first, 0) == -1);   /* a site this lift lacks: nothing attached */
    CHECK(hos_site_call(&c, 0) == 0 && n == 0);   /* a site with no handler: nothing runs */
    CHECK(hos_site_attach("alpha", first, (void *)1) == 0 && hos_site_attach("alpha", second, 0) == 0 && *a64_site_bytes[0] == 1);
    CHECK(hos_site_call(&c, 0) == 0 && n == 2 && order[0] == 1 && order[1] == 2);   /* an after site: all, in order */
    n = 0;
    CHECK(hos_site_attach("gamma", first, (void *)1) == 2 && hos_site_attach("gamma", second, 0) == 2);
    CHECK(hos_site_call(&c, 2) == 1 && n == 1);   /* the first that says the function is done stops the rest */
    n = 0;
    CHECK(hos_site_call(&c, 1) == 0 && n == 1 && order[0] == 9);
    CHECK(hos_site_call(&c, 3) == 0 && hos_site_call(&c, 1000) == 0);   /* past the lift's sites: nothing */
    int k = 0;
    while (hos_site_attach("alpha", second, 0) == 0) k++;
    CHECK(k > 0 && k < 64);   /* a site's handlers are bounded: a full site refuses one more */
    printf("PASS: host/hook_sites.c attaches by name and calls in order\n");
    return 0;
}
'''


def check_host(cc):
    """host/hook_sites.c compiled with a made-up site table (and a hos.h giving only Ctx), run"""
    import subprocess
    with tempfile.TemporaryDirectory(prefix="hook-sites-host-") as d:
        with open(os.path.join(d, "hos.h"), "w", encoding="utf-8") as f:
            f.write("#pragma once\n#include <stdint.h>\ntypedef struct { uint64_t x[32]; } Ctx;\n")
        with open(os.path.join(d, "fixture.c"), "w", encoding="utf-8") as f:
            f.write(HOST_FIXTURE)
        exe = os.path.join(d, "fixture.exe")
        host = os.path.join(ROOT, "host")
        # (copied beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for name in ("hook_sites.h", "hook_sites.c"):
            shutil_copy(os.path.join(host, name), d)
        made = [hooks.Site(i, n, w, [], 0, "main", None, None, "")
                for i, (n, w) in enumerate((("alpha", "after"), ("beta", "after"), ("gamma", "entry")))]
        sites_c = hooks.write(d, made)
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", os.path.join(d, "fixture.c"),
                        os.path.join(d, "hook_sites.c"), sites_c, "-o", exe], check=True)
        r = subprocess.run([exe], capture_output=True, text=True)
        if r.returncode != 0:
            fail("host/hook_sites.c: " + (r.stderr or r.stdout).strip())
    print("ok   host: attached by name (at start too), called in order, stopped by a done function, bounded")


def shutil_copy(src, dst):
    import shutil
    shutil.copy(src, dst)


RUN_ALL_ARGS = ["--cc", "gcc"]


def main():
    import argparse
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_parse()
    check_resolve()
    check_install()
    check_emitted()
    check_written()
    check_tables()
    check_host(a.cc)
    check_run(a.cc)
    print("PASS: hook sites: the table, the resolver and what a site compiles to")


if __name__ == "__main__":
    main()
