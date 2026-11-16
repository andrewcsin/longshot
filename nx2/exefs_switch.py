"""(longshot) A mod's ExeFS patches switched at a start, without a build: both versions of the code they change.

The mods' patches are written into main before the lift translates it (nx2/exefs_patches.py), so until now a mod with
patches that was switched on or off needed the game built again. Here the lift translates the code such a mod changes
both ways, and the game picks one at its start (host/mod_switch.c):

- The patches of every mod with code are built in, of a mod that is off too (plan). Each such mod is a switch: a byte of
  hos_patch_on[], 1 while its mod is on.
- A function is what the lift walks from an entry (a64_lift.Lifter.walk). The lift has walked each one over main with
  every switch on. Every function that holds a word a switch wrote is walked again for each other state of the switches
  that touch it, over main as that state has it (View), with the same entries. Where a walk meets words of a further
  switch, that switch is one of the function's too.
- The function as the lift wrote it (every switch on) gets one line at its top: when its switches are not all on, it
  tail calls the version for their state (dispatch). Those versions are in a64_switch.c (write), each under its
  function's own name, which a #define around it changes to f_<addr>__s<state>: so the game's own edits of the lifted
  C (nx2/oot_patches.py, which find a function by its head, and the page marks) are made in them as in the function
  itself (nx2/chunks.py edit_c). Every other function is written once, as before.
- A code cave needs no rule: it is part of the versions that reach it, or a function of its own that only they call.
- A switch that writes data may change a jump table the lift read (a `switch` whose targets come from a table in
  .rodata): each indirect jump's table is read again with that switch off, and where its targets differ the jump's
  function is one of the switch's (table_touch).
- The game's memory: a64_switch.c also has, for every byte a switch writes, the game's own byte and each mod's, in the
  list's order; the host writes the bytes of the mods that are on into the loaded image before the game's code runs
  (code can read its own bytes: tables in a cave, literal loads). image.bin holds them as with every switch on.

What is not switched, and built in as before (on: applied; off: left out):
- a mod that changes a place where Longshot itself hooks the game's code (exefs_patches.port_sites): the hook is found
  by its instruction, so it would be missing from the version without the mod;
- past MAX_SETS mods with code; and with LONGSHOT_PATCH_SWITCH=0 every mod (=on: only the mods that are on at the build
  are switches, so no code of a mod that is off is in the game);
- where more than CAP switches touch one function (a version for each of their states: 2 to the power of their number),
  the ones lowest in the list are built in for good (demote): the lift decides that, after the plan.

LONGSHOT_PATCH_SWITCH is not in the lift's key by its name: what it changes is in the files' list, which is.
"""
import collections
import copy
import os
import struct

FILE = "a64_switch.c"   # (in the gen folder; not code_*.c: its functions are second versions, counted nowhere)
FLAG = "hos_patch_on"
CAP = 2                 # (switches a function: 4 versions)
MAX_SETS = 64
GAME, ALWAYS = 0xFF, 0xFE   # (hos_patch_write_set: the game's own byte; a byte of a mod built in for good)
ENV = "LONGSHOT_PATCH_SWITCH"


def mode():
    """all (every mod with code is a switch), on (only the mods that are on at the build) or off"""
    v = os.environ.get(ENV, "").strip().lower()
    return "off" if v in ("0", "false", "off", "no") else "on" if v == "on" else "all"


# ---- the plan (nx2/exefs_patches.py collect: before the lift, from the files alone)

def plan(main, files, sites, log=print):
    """Gives each mod with code its switch: f["switch"] = its number for each of its code and data files, None for the
    files of a mod that is not switched. A file of a mod that is off and not switched is left out as before (kind "off",
    no writes). files: collect's, every file classified whether its mod is on or off; sites: [(main offset, length)] of
    the places Longshot hooks. Returns the mods switched, in the list's order"""
    how = mode()
    mods = collections.OrderedDict()
    for f in files:
        f["switch"] = None
        mods.setdefault(f["mod"], []).append(f)
    switched = []
    for mod, fs in mods.items():
        code = [f for f in fs if f["kind"] in ("code", "data")]
        why = ""
        if code:
            written = {o for f in code for o, _ in f["writes"]}
            hooked = sorted(o for o, n in sites if any(x in written for x in range(o, o + n)))
            if how == "off" or (how == "on" and not fs[0]["on"]):
                why = "%s=%s" % (ENV, os.environ.get(ENV))
            elif hooked:
                why = "it changes main+%X, where Longshot hooks the game's code" % hooked[0]
            elif len(switched) >= MAX_SETS:
                why = "more than %d mods with code" % MAX_SETS
            if not why:
                for f in code:
                    f["switch"] = len(switched)
                switched.append(mod)
            elif how != "off":
                log("exefs: %s: its switch takes a build (%s)" % (mod, why))
        if not fs[0]["on"]:
            for f in fs:
                if f["switch"] is None:   # (a mod that is off and no switch: not in the game, as before)
                    f["kind"], f["note"], f["writes"] = "off", "", []
    if switched:
        log("exefs: %d mod%s switched at a start, without a build: %s" % (len(switched), "" if len(switched) == 1 else "s",
                                                                         ", ".join(switched)))
    return switched


# ---- the lift's side

class Sets:
    """What the lift's main carries of the plan (exefs_patches.apply): the switches, and every byte written where a
    switch writes, in the list's order"""

    def __init__(self, main):
        files = [f for f in getattr(main, "exefs_files", None) or [] if f["kind"] in ("code", "data")]
        game = getattr(main, "exefs_game", {})
        self.base = main.base
        self.code_end = main.base + main.segments[1][0]
        self.sets = []      # [{"mod", "on", "files": [(file, hash)]}], a switch each
        self.state = []     # each switch: "switch", or built in for good: "on" (applied), "off" (left out)
        index = {}
        for f in files:
            k = f.get("switch")
            if k is not None:
                if k not in index:
                    index[k] = len(self.sets)
                    self.sets.append({"mod": f["mod"], "on": bool(f["on"]), "files": []})
                    self.state.append("switch")
                self.sets[index[k]]["files"].append((f["file"], f["hash"]))
        places = {main.base + o for f in files if f.get("switch") is not None for o, _ in f["writes"]}
        self.game = {a: game.get(a - main.base, 0) for a in places}
        self.at = collections.defaultdict(list)   # address -> [(switch or None: a mod built in as before, byte)], in order
        self.of = collections.defaultdict(set)    # switch -> the addresses it writes
        for f in files:
            k = index.get(f.get("switch"))
            for o, b in f["writes"]:
                a = main.base + o
                if a in places:
                    self.at[a].append((k, b))
                    if k is not None:
                        self.of[k].add(a)
        self.touch = collections.defaultdict(set)   # code word -> the switches that write it
        for k, addrs in self.of.items():
            for a in addrs:
                if a < self.code_end:
                    self.touch[a & ~3].add(k)

    def live(self):
        return {k for k, s in enumerate(self.state) if s == "switch"}

    def left_out(self):
        return frozenset(k for k, s in enumerate(self.state) if s == "off")

    def byte(self, a, off):
        """The byte at a with the switches of `off` off (the others on)"""
        b = self.game[a]
        for k, v in self.at[a]:
            if k is None or k not in off:
                b = v
        return b

    def number(self):
        """{switch: its byte of hos_patch_on[]}: the live ones, in the list's order"""
        return {k: i for i, k in enumerate(sorted(self.live()))}

    def touching(self, body):
        """The live switches that write a word of this function body"""
        live = self.live()
        small, big = (self.touch, body) if len(self.touch) < len(body) else (body, self.touch)
        out = set()
        for pc in small:
            if pc in big:
                out |= self.touch[pc] & live
        return out


class View:
    """The lift's image with some switches off: its words, code and bytes, as a64_lift.Lifter reads them"""

    def __init__(self, img, sets, off):
        self.img = img
        self.over = {a: sets.byte(a, off) for k in off for a in sets.of[k]}
        self.words = {a & ~3 for a in self.over}

    def in_code(self, pc):
        return self.img.in_code(pc)

    def read(self, a, n):
        raw = bytearray(self.img.read(a, n))
        if self.over:
            for x in (range(a, a + n) if n <= len(self.over) else [x for x in self.over if a <= x < a + n]):
                if x in self.over:
                    raw[x - a] = self.over[x]
        return bytes(raw)

    def word(self, pc):
        if pc in self.words:
            return struct.unpack("<I", self.read(pc, 4))[0]
        return self.img.word(pc)


class Switch:
    """What install() found: sets (Sets), funcs {entry: (its switches, in order, [(state bits, name)])}, texts {name:
    C text}, refs (the C names those texts call), stats"""

    def __init__(self, sets):
        self.sets = sets
        self.funcs = {}
        self.texts = collections.OrderedDict()
        self.refs = set()
        self.stats = collections.Counter()


def _tables(X, body):
    return {pc: tuple(X.jt.get(pc) or ()) for pc, (k, _w) in body.items() if k[0] == "br"}


def _viewer(L, img, sets, off, cache):
    """L as it walks and emits over main with the switches of `off` off: its own bodies and jump tables"""
    if off not in cache:
        X = copy.copy(L)
        X.img = View(img, sets, off)
        X.funcs = dict(L.funcs)
        X.jt = dict(L.jt)
        X.jt_missing = {}
        X.__dict__.pop("_preds", None)
        X.__dict__.pop("emit_function", None)
        cache[off] = X
    return cache[off]


def _rewalk(L, img, sets, k, log):
    """A switch that is off was built in for good as left out (demote): the functions the lift walked over its words
    are walked again without it, and written that way"""
    import a64_lift
    words = {a & ~3 for a in sets.of[k] if a < sets.code_end}
    view = View(img, sets, sets.left_out())
    if any(a >= sets.code_end for a in sets.of[k]):   # (and the jumps whose tables are in data it wrote: table_touch)
        X = _viewer(L, img, sets, sets.left_out(), {})
        for pc, targets in list(L.jt.items()):
            kind = a64_lift.classify(L.img.word(pc), pc)
            if kind[0] == "br" and tuple(X.jump_table(pc, kind[1]) or ()) != tuple(targets):
                words.add(pc)
    n = 0
    for e in sorted(e for e, (body, _) in L.funcs.items() if e not in L.hooks and not words.isdisjoint(body)):
        for pc, (kind, _w) in L.funcs[e][0].items():
            if kind[0] == "br":
                L.jt.pop(pc, None)
        if not view.in_code(e):
            continue
        real, L.img = L.img, view
        L.__dict__.pop("_preds", None)
        try:
            L.funcs[e] = L.walk(e)
        finally:
            L.img = real
            L.__dict__.pop("_preds", None)
        n += 1
    log("exefs: %s is left out of the game (it is off): %d functions translated without it" % (sets.sets[k]["mod"], n))


def table_touch(L, img, sets, cache):
    """A switch that writes data, with a jump table the lift read in it: the jump is marked as a word that switch
    writes, so its function gets a version with the table as the game has it. Returns how many jumps"""
    import a64_lift
    left = sets.left_out()
    n = 0
    for k in sorted(sets.live()):
        if not any(a >= sets.code_end for a in sets.of[k]):
            continue
        X = _viewer(L, img, sets, frozenset({k}) | left, cache)
        for pc, targets in list(L.jt.items()):
            if k in sets.touch.get(pc, ()):
                continue
            kind = a64_lift.classify(L.img.word(pc), pc)
            if kind[0] == "br" and tuple(X.jump_table(pc, kind[1]) or ()) != tuple(targets):
                sets.touch[pc].add(k)
                n += 1
    return n


def analyse(L, img, sets, log=print):
    """{entry: (its switches in order, [(state bits, the lifter view of that state or None when it is the function as
    written)])} for the functions whose code depends on a switch. A function more than CAP switches touch has the ones
    lowest in the list built in for good, and the analysis starts again"""
    while True:
        cache, out, over = {}, {}, None
        left = sets.left_out()
        tables = table_touch(L, img, sets, cache)
        if tables:
            log("exefs: %d jump tables are in data a switched mod writes: their functions are switched too" % tables)
        words = {pc for pc, ks in sets.touch.items() if ks & sets.live()}
        for e in sorted(e for e, (body, _) in L.funcs.items()
                        if e not in L.hooks and e not in L.plt and not words.isdisjoint(body)):
            mine = sets.touching(L.funcs[e][0])
            while over is None:
                if len(mine) > CAP:
                    over = (e, sorted(mine))
                    break
                ks = sorted(mine)
                versions, more = [], set()
                for bits in range((1 << len(ks)) - 1):   # (every state but all on, which is the function as written)
                    off = frozenset(k for i, k in enumerate(ks) if not bits >> i & 1) | left
                    X = _viewer(L, img, sets, off, cache)
                    if not X.img.in_code(e) or X.img.word(e) == 0:   # (code only with the mod: nothing calls it without)
                        versions.append((bits, None, None))
                        continue
                    X.funcs[e] = X.walk(e)
                    more = sets.touching(X.funcs[e][0]) - mine
                    if more:
                        break
                    same = X.funcs[e] == L.funcs[e] and _tables(X, X.funcs[e][0]) == _tables(L, L.funcs[e][0])
                    versions.append((bits, None if same else X, X.funcs[e]))
                if more:
                    mine |= more
                    continue
                if any(X is not None for _, X, _ in versions):
                    out[e] = (ks, versions)
                break
            if over:
                break
        if over is None:
            return out
        e, ks = over
        for k in ks[CAP:]:
            sets.state[k] = "on" if sets.sets[k]["on"] else "off"
            log("exefs: f_%08x is changed by %d mods that could be switched (at most %d): %s is built in for good, its switch "
                "takes a build" % (e, len(ks), CAP, sets.sets[k]["mod"]))
            if sets.state[k] == "off":
                _rewalk(L, img, sets, k, log)


def _translate(keys):
    """The translator's C for the instructions of keys ({key: (pc, word)}), as a64_lift.Lifter.write makes them: ({key:
    (text, flags)}, the FPX shapes they use)"""
    import a64emit
    import a64_lift
    order = list(keys)
    tx, fl = a64emit.translate([keys[x] for x in order])
    fpx = set()
    return dict(zip(order, zip((a64_lift.op_text(t, fpx) for t in tx), fl))), fpx


def install(L, img, log=print, translate=None):
    """(nx2/lift.py, after the discovery and before the C is written) Finds the functions the switches change, makes the
    C of their other versions, and leaves what the writing needs in L.switch (nx2/chunks.py write: dispatch). Returns
    the Switch, or None when main carries no plan (no mods with code)"""
    import a64_lift
    main = next((m for m in getattr(img, "modules", []) if m.name == "main"), None)
    L.switch = None
    if main is None or not getattr(main, "exefs_files", None):
        return None
    sets = Sets(main)
    sw = Switch(sets)
    L.switch = sw
    if not sets.sets:
        return sw
    found = analyse(L, img, sets, log)
    keys = {}
    for e, (ks, versions) in found.items():
        for bits, X, _ in versions:
            if X is not None:
                for pc, (k, w) in X.funcs[e][0].items():
                    if k[0] == "op":
                        keys.setdefault((w, pc) if a64_lift.pc_relative(w) else w, (pc, w))
    texts, fpx = (translate or _translate)(keys)
    if fpx:   # (a64_fpx.h, which the writing makes from the functions as written: these versions' shapes too)
        base = a64_lift.fpx_header
        a64_lift.fpx_header = lambda used: base(set(used) | fpx)
    for e in sorted(found):
        ks, versions = found[e]
        head = "void f_%08x(" % e
        made = {}      # a version's text -> its name: two states with the same code share one
        names = []
        for bits, X, _ in versions:
            if X is None:
                names.append((bits, None))
                continue
            text, refs = X.emit_function(e, texts)
            if text.count(head) != 1:
                raise SystemExit("exefs_switch: f_%08x's text has no head of its own" % e)
            if text not in made:
                made[text] = "f_%08x__s%d" % (e, bits)
                sw.texts[made[text]] = "#define f_%08x %s\n%s#undef f_%08x\n" % (e, made[text], text, e)
                sw.refs |= set(refs)
                sw.stats["versions"] += 1
                sw.stats["instructions"] += len(X.funcs[e][0])
            names.append((bits, made[text]))
        sw.funcs[e] = (ks, names)
    sw.stats["functions"] = len(sw.funcs)
    live = sorted(sets.live())
    log("exefs: switched at a start: %d mod%s (%s); %d functions have %d more versions (%d instructions)" % (
        len(live), "" if len(live) == 1 else "s", ", ".join(sets.sets[k]["mod"] for k in live) or "none", len(sw.funcs),
        sw.stats["versions"], sw.stats["instructions"]))
    return sw


def dispatch(sw, e, text, refs):
    """(nx2/chunks.py write) f_<e> as the lift wrote it, with the line at its top that leaves for another version when
    its switches are not all on; and what it calls"""
    ks, names = sw.funcs[e]
    head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % e
    if text.count(head) != 1:
        raise SystemExit("exefs_switch: f_%08x's text has no head of its own" % e)
    number = sw.sets.number()
    state = " | ".join("%s[%d]%s" % (FLAG, number[k], " << %d" % i if i else "") for i, k in enumerate(ks))
    full = (1 << len(ks)) - 1
    # (a state whose code is the function's own, or that never comes here: no case; the function goes on)
    cases = "".join(" if (_s == %du) { TAILCALL(%s); }" % (bits, name) for bits, name in names if name)
    line = "{ extern uint8_t %s[]; const unsigned _s = %s; if (_s != %du) {%s } }\n" % (FLAG, state, full, cases)
    return text.replace(head, head + line, 1), set(refs) | {name for _, name in names if name}


def _c_string(s):
    return '"' + "".join(chr(b) if 32 <= b < 127 and chr(b) not in '"\\?' else "\\%03o" % b for b in s.encode("utf-8")) + '"'


def _array(kind, name, values, fmt):
    body = ", ".join(fmt % v for v in values) if values else "0"
    return "const %s %s[] = {%s};\n" % (kind, name, body)


def tables(sw):
    """The C of what the host reads (host/mod_switch.c): the switches, their patch files, and the bytes"""
    sets = sw.sets if sw else None
    live = sorted(sets.live()) if sets else []
    number = sets.number() if sets else {}
    names = [sets.sets[k]["mod"] for k in live]
    files = [(number[k], int(h, 16), f) for k in live for f, h in sets.sets[k]["files"]]
    writes = []
    left = sets.left_out() if sets else frozenset()
    if live or left:
        # (every place a switch writes, and those of a mod left out for good, whose bytes image.bin has: first what is there
        # with every switch off, then each byte written there in the list's order, applied when its mod is on)
        places = sorted({a for k in set(live) | left for a in sets.of[k]})
        base = frozenset(live) | left
        writes = [(a, sets.byte(a, base), GAME) for a in places]
        for a in places:
            for k, b in sets.at[a]:
                if k in number:
                    writes.append((a, b, number[k]))
                elif k is None or sets.state[k] == "on":
                    writes.append((a, b, ALWAYS))
    out = ["/* Generated by nx2/exefs_switch.py: the mods' ExeFS patches the game switches at its start (host/mod_switch.c),\n"
           "   and the other versions of the functions they change. */\n",
           "const uint32_t hos_patch_count = %d;\n" % len(live),
           "uint8_t %s[%d];\n" % (FLAG, max(1, len(live))),
           "const char *const hos_patch_mod[] = {%s};\n" % (", ".join(_c_string(n) for n in names) or "0"),
           "const uint32_t hos_patch_file_count = %d;\n" % len(files),
           _array("uint8_t", "hos_patch_file_set", [f[0] for f in files], "%d"),
           _array("uint32_t", "hos_patch_file_hash", [f[1] for f in files], "0x%08xu"),
           "const char *const hos_patch_file_name[] = {%s};\n" % (", ".join(_c_string(f[2]) for f in files) or "0"),
           "const uint32_t hos_patch_write_count = %d;\n" % len(writes),
           _array("uint32_t", "hos_patch_write_addr", [w[0] for w in writes], "0x%xu"),
           _array("uint8_t", "hos_patch_write_byte", [w[1] for w in writes], "%d"),
           _array("uint8_t", "hos_patch_write_set", [w[2] for w in writes], "%d")]
    return "".join(out)


def write(sw, gen):
    """(nx2/lift.py, after the C is written and before it is edited) a64_switch.c: the tables, and the versions made by
    install(). Written by every lift, with no switches too (the host reads the count)"""
    text = "".join(sw.texts.values()) if sw else ""
    names = (set(sw.refs) | set(sw.texts) | {"f_%08x" % e for e in sw.funcs}) if sw else set()
    head = '#include "a64.h"\n'
    if "recomp_sj_setjmp(" in text:
        head += "__attribute__((returns_twice)) int recomp_sj_setjmp(void **slot);\n"
    head += "".join("void %s(Ctx *A64_NOESC);\n" % n for n in sorted(names))
    path = os.path.join(gen, FILE)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(head + tables(sw) + text)
    return path
