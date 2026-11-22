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
- The function as written, in its chunk (or the hot file, at -O2 with the profile), is the state the mods are in at
  the build: the player runs that one until a switch is flipped (install, written: where that state's code differs
  from the lift's, every switch on, the two texts change places, and the lift's goes to a64_switch.c as one more
  version). It gets one line at its top: when its switches are not in that state, it tail calls the version for
  theirs (line). Those versions are in a64_switch.c (write), each under its function's own name, which a #define
  around it changes to f_<addr>__s<state>: so the game's own edits of the lifted C (nx2/oot_patches.py, which find a
  function by its head, and the page marks) are made in them as in the function itself, each version by itself (edit).
  The line goes in after those edits (nx2/chunks.py edit_c: add_lines), so they see the function as the lift wrote it.
  Every other function is written once, as before. Which state is written is not in the lift's key (a kept
  translation stays right for every state, only slower in the others): the state of the build that translated.
- A code cave needs no rule: it is part of the versions that reach it, or a function of its own that only they call.
- A switch may change a jump table the lift read (a `switch` whose targets come from a table in .rodata, found
  through the code before the jump): each indirect jump's table is read again with the switches off, and where its
  targets differ the jump's function is one of the switch's (table_touch).
- The lift takes its entries from main with every switch on. The calls of the game's own words, and of each switched
  mod's own, at every place such a mod writes are entries too (entries, and plain_image for the addresses ADR forms),
  so a function only the unpatched code calls is one in every state. Where a version would still stop at code that is
  no function, its switches are built in for good (analyse).
- The game's memory: a64_switch.c also has, for every byte a switch writes, the game's own byte and each mod's, in the
  list's order; the host writes the bytes of the mods that are on into the loaded image before the game's code runs
  (code can read its own bytes: tables in a cave, literal loads). image.bin holds them as with every switch on.
- Nothing the lift writes names a mod or a file: a64_switch.c has numbers and bytes, exactly what the lift's key is
  made of (exefs_patches.bytes_key), so a kept translation is right for any files that write the same bytes in the
  same order. Which file is of which switch is in exefs_patches.txt (write_list: "code+switch<n>"), written by every
  build, and a64_switch.c says what became of each number of the plan (its byte, built in for good, left out).

What is not switched, and built in as before (on: applied; off: left out), its files' note saying why:
- a mod that changes a place where Longshot itself hooks the game's code (exefs_patches.port_sites): the hook is found
  by its instruction, so it would be missing from the version without the mod. exefs_patches.collect refuses such a mod
  whole before the plan (port_hooks: Modding API spec 8.4), so this holds only for a caller of plan that has not;
- a mod with a code module (exefs/subsdk*, nx2/exefs_modules.py: barred by exefs_patches.collect): the module is built
  in only while its mod is on at the build, and starts with the game whatever a switch says;
- a mod that writes one of the game's import stubs, or makes one (plt_stub): the lift takes a stub as a call of its
  target, with no line of its own;
- past MAX_SETS mods with code; and with LONGSHOT_PATCH_SWITCH=0 every mod (=on: only the mods that are on at the build
  are switches, so no code of a mod that is off is in the game);
- two switched mods whose hooks' ways back (exefs_patches.make_returns) depend on the other being there (entangled);
- where more than CAP switches touch one function (a version for each of their states: 2 to the power of their number),
  the ones last in the switches' order (plan: it follows what each mod writes, not the list) are built in for good,
  each as its mod is at the build: the lift decides that, after the plan (analyse).

The lift's key (exefs_patches.bytes_key) holds what the switched mods write, their numbers and, where two of them write
one byte, their order; not whether a mod is on, nor the order of mods that do not meet. So a mod switched, mods reordered
that do not overlap, or another profile with the same accepted code mods keep the translation (Modding API spec 5.4).
Where a mod's state is in the translated code, a build translates again exactly then: a switch the lift built in for
good (analyse) whose mod is now in the other state (rebuilt_for, nx2/make_game.py), and a mod that is no switch at all
(not in the list above: its bytes are applied or not, which the key holds).

LONGSHOT_PATCH_SWITCH is not in the lift's key by its name: what it changes is in the files' list, which is.
"""
import collections
import copy
import os
import re
import struct

FILE = "a64_switch.c"   # (in the gen folder; not code_*.c: its functions are second versions, counted nowhere)
# (a64_switch_<n>.c beside it: the n-th other version of each switched function, one version of a function a file, so the
# versions of a giant compile side by side, each cut into pieces as a chunk's (nx2/build.py SWITCH_FILES, split_giants))
VERSION_FILE = re.compile(r"a64_switch_(\d+)\.c")
FLAG = "hos_patch_on"
CAP = 2                 # (switches a function: 4 versions)
MAX_SETS = 64
GAME, ALWAYS = 0xFF, 0xFE   # (hos_patch_write_set: the game's own byte; a byte of a mod built in for good)
BUILT_IN, LEFT_OUT = 0xFE, 0xFD   # (hos_patch_plan: a switch of the plan built in for good, as applied or as left out)
ENV = "LONGSHOT_PATCH_SWITCH"


def mode():
    """all (every mod with code is a switch), on (only the mods that are on at the build) or off"""
    v = os.environ.get(ENV, "").strip().lower()
    return "off" if v in ("0", "false", "off", "no") else "on" if v == "on" else "all"


# ---- the plan (nx2/exefs_patches.py collect: before the lift, from the files alone)

def plan(main, files, sites, log=print, barred=None):
    """Gives each mod with code its switch: f["switch"] = its number for each of its code and data files, None for the
    files of a mod that is not switched. A file of a mod that is off and not switched is left out as before (kind "off",
    no writes); a mod whose code was not accepted (kind "unaccepted") is no switch and keeps its kind, on or off. files:
    collect's, every file classified whether its mod is on or off; sites: [(main offset, length)] of the places Longshot
    hooks; barred: {mod: why it is no switch} (a code module, entangled). A mod that is no switch and is on gets the reason
    in its files' notes (the Mods tab: it is switched by a build). Returns the mods switched, in the list's order"""
    barred = barred or {}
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
            elif mod in barred:
                why = barred[mod]
            elif plt_stub(main, code) is not None:
                why = ("it changes the game's import stub at main+%X, which the translation reads as a call of what it "
                       "imports" % plt_stub(main, code))
            elif len(switched) >= MAX_SETS:
                why = "more than %d mods with code" % MAX_SETS
            if not why:
                for f in code:
                    f["switch"] = len(switched)
                switched.append(mod)
            elif how != "off":
                log("exefs: %s: its switch takes a build (%s)" % (mod, why))
                if fs[0]["on"]:   # (the Mods tab's note: switched off, its code stays until a build, and why)
                    for f in code:
                        f["note"] = "; ".join(([f["note"]] if f["note"] else []) + ["switched only by a build: " + why])
        if not fs[0]["on"]:
            for f in fs:
                if f["switch"] is None and f["kind"] != "unaccepted":   # (a mod that is off and no switch: not in the game, as
                    f["kind"], f["note"], f["writes"] = "off", "", []   # before; one not accepted is listed as such)
    # (the switches are numbered by what they write, not by the list's place: by the first byte each writes, then by all it
    # writes. a64_switch.c's tables are by number, and the lift's key (exefs_patches.bytes_key) holds the numbers, so two lists
    # with the same mods in another order, or other mods on or off, number them alike and share one translation; mods that
    # write the same bytes alike keep the list's order between them. Where more than CAP switches meet in one function, the
    # last ones in this order are built in for good: analyse)
    import hashlib
    first, digest = {}, {}
    for mod in switched:
        h = hashlib.sha1(b"exefs-switch-mod\0", usedforsecurity=False)
        first[mod] = min((o for f in mods[mod] if f["switch"] is not None for o, _ in f["writes"]), default=0)
        for f in mods[mod]:
            if f["switch"] is not None:
                h.update(struct.pack("<I", len(f["writes"])))
                for o, b in f["writes"]:
                    h.update(struct.pack("<IB", o, b))
        digest[mod] = h.digest()
    number = {mod: n for n, mod in enumerate(sorted(switched, key=lambda m: (first[m], digest[m], switched.index(m))))}
    for mod in switched:
        for f in mods[mod]:
            if f["switch"] is not None:
                f["switch"] = number[mod]
    if switched:
        log("exefs: %d mod%s switched at a start, without a build: %s" % (len(switched), "" if len(switched) == 1 else "s",
                                                                         ", ".join(switched)))
    return switched


def _plt_words(w):
    """a64-kit's PLT stub (a64_lift.Lifter.plt_target): adrp x16; ldr x17, [x16, #]; add x16, x16, #; br x17"""
    return ((w[0] & 0x9F00001F) == 0x90000010 and (w[1] & 0xFFC003FF) == 0xF9400211 and (w[2] & 0xFFC003FF) == 0x91000210
            and w[3] == 0xD61F0220)


def plt_stub(main, code):
    """The main offset of an import stub (PLT) the files in code write a word of, in the game's code or as the files make
    it, or None. The lift takes such a stub as a call of its target wherever the code calls it (a64_lift: callee, plt), not as
    a function with a line of its own, so a mod that writes one cannot be switched: it is barred, as one at a place Longshot
    hooks. main: exefs_patches.Main (None: nothing to look at)"""
    image, end = getattr(main, "image", None), getattr(main, "code_end", None)
    if image is None or end is None:
        return None
    own = {}
    for f in code:
        own.update((o, b) for o, b in f["writes"])
    for w in sorted({o & ~3 for o in own if o < end}):
        for s in range(max(0, w - 12), w + 1, 4):
            if s + 16 > end:
                continue
            for over in ({}, own):
                words = [struct.unpack("<I", bytes(over.get(x, image[x]) for x in range(s + 4 * i, s + 4 * i + 4)))[0]
                         for i in range(4)]
                if _plt_words(words):
                    return s
    return None


def entangled(main, files):
    """{mod: why} for the switched mods whose patches the build's whole-list step would write differently with another
    switched mod there or not. That step is make_returns (nx2/exefs_patches.py): a hook entered with BL that goes back
    with B has the B written as RET, when the image with every file applied shows the routine is entered from that call
    alone and is all the patches' own. A mod that is off is in that image now, so its bytes could decide whether a mod
    that is on gets its RET, and the other way round: the game would then run a mod's hook as it was made for another
    state. Such mods are no switches: built in or left out as they are at the build, where the step sees exactly what
    the game has. Compared with the whole list: each switched mod out (the others there), and each switched mod alone
    (every other switched mod out), and every switched mod out; and in each, every file that applies, the files of mods
    that are no switch too (built in for good, their RET decided with a switched mod's bytes there that may be off). A
    mod that is no switch and changes is not named (it is no switch already): the switched mods whose absence changed it
    are. files: collect's after plan and overlaps (not changed here)"""
    import exefs_patches
    quiet = lambda *_: None
    mods = []
    for f in files:
        if f.get("switch") is not None and f["mod"] not in mods:
            mods.append(f["mod"])
    if not mods:
        return {}

    def made(without=()):
        part = copy.deepcopy([f for f in files if f["mod"] not in without])
        exefs_patches.make_returns(main, part, log=quiet)
        return {(f["mod"], f["file"]): f["writes"] for f in part if f["kind"] in ("code", "data")}
    full = made()
    out = {}
    seen = set()   # (the files' mods that changed in a comparison before the last)

    def changed(without):
        got = [mod for (mod, name), writes in made(without).items() if writes != full[(mod, name)]]
        seen.update(got)
        return got
    for other in mods:   # (one switched mod out, the others there)
        for mod in changed({other}):
            if mod in mods:
                out.setdefault(mod, "its hook goes back another way when %s is in the game" % other)
            out.setdefault(other, "the hook of %s goes back another way when it is in the game" % mod)
    if len(mods) > 1:
        for mod in mods:   # (it alone on: every other switched mod out)
            rest = [m for m in mods if m != mod]
            for m in changed(set(rest)):
                if m == mod:   # (it is built in for good then; the plan again tells whether the others still meet it)
                    out.setdefault(mod, "its hook goes back another way when the other switched mods are out of the game")
                elif m not in mods:   # (a mod built in for good: whichever of them it was, they are its)
                    for other in rest:
                        out.setdefault(other, "the hook of %s goes back another way when it is in the game" % m)
        before = set(seen)
        for m in changed(set(mods)):   # (every switched mod out: a mod built in for good that no single one explains)
            if m in before:
                continue
            for other in mods:
                out.setdefault(other, "the hook of %s goes back another way when it is in the game" % m)
    return out


# ---- the lift's side

def entries(img):
    """(nx2/image.py, after the image has found its entries, which it takes from main with every switch on) The calls
    of the other states: at every place a switched mod writes, the BL targets of the game's own words and of each such
    mod's own words are entries too. A function the game calls from one place only, with no unwind entry of its own, is
    an entry only through that call; a mod that replaces the call took it away, and the version of the caller with the
    mod off would call code the lift has no function for (a trap). Returns how many it added"""
    main = next((m for m in getattr(img, "modules", []) if m.name == "main"), None)
    files = [f for f in getattr(main, "exefs_files", None) or [] if f["kind"] in ("code", "data") and f.get("switch") is not None]
    if not files:
        return 0
    game = main.exefs_game
    code_end = main.segments[1][0]
    new = set()
    for f in files:
        own = dict(map(tuple, f["writes"]))
        for off in {o & ~3 for o in own if o < code_end}:
            for over in ({}, own):
                w = struct.unpack("<I", bytes(over.get(o, game.get(o, main.image[o])) for o in range(off, off + 4)))[0]
                if (w & 0xFC000000) == 0x94000000:
                    t = main.base + off + 4 * ((w & 0x3FFFFFF) - (1 << 26) if w & (1 << 25) else w & 0x3FFFFFF)
                    if img.in_code(t):
                        new.add(t)
    new -= img.entries
    img.entries |= new
    return len(new)


def plain_image(img, data, base):
    """(nx2/lift.py) image.bin's bytes (data, from address base) with every switched mod's bytes taken back: what the
    lift looks through for the code addresses the game's own words form with ADR, as it does through image.bin (with
    every switch on) for nx2/adr_entries.py. None when no mod is switched"""
    main = next((m for m in getattr(img, "modules", []) if m.name == "main"), None)
    files = [f for f in getattr(main, "exefs_files", None) or [] if f["kind"] in ("code", "data") and f.get("switch") is not None]
    if not files:
        return None
    out = bytearray(data)
    for f in files:
        for o, _ in f["writes"]:
            out[main.base + o - base] = main.exefs_game[o]
    return bytes(out)


class Sets:
    """What the lift's main carries of the plan (exefs_patches.apply): the switches, and every byte written where a
    switch writes, in the list's order"""

    def __init__(self, main):
        files = [f for f in getattr(main, "exefs_files", None) or [] if f["kind"] in ("code", "data")]
        game = getattr(main, "exefs_game", {})
        self.base = main.base
        self.code_end = main.base + main.segments[1][0]
        # (by the plan's numbers, which follow what each switch writes (plan), not the list's order: a64_switch.c's plan table
        # is by these numbers, as exefs_patches.txt's "+switch<n>" are)
        numbers = sorted({f["switch"] for f in files if f.get("switch") is not None})
        index = {k: i for i, k in enumerate(numbers)}
        self.sets = [{"mod": "", "on": False, "files": []} for _ in numbers]   # a switch each: {"mod", "on", "files": [(file, hash)]}
        self.state = ["switch"] * len(numbers)   # each switch: "switch", or built in for good: "on" (applied), "off" (left out)
        for f in files:
            k = f.get("switch")
            if k is not None:
                s = self.sets[index[k]]
                if not s["files"]:
                    s["mod"], s["on"] = f["mod"], bool(f["on"])
                s["files"].append((f["file"], f["hash"]))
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
    """What install() found: sets (Sets), funcs {entry: (its switches, in order, [(state bits, name)] for each state but
    the one written, the state the function is written in)}, swap {entry: (text, refs)} for the functions written in
    another state than every switch on (written()), texts {name: C text}, refs (the C names those texts call), written
    {entry: the function's text as written} (filled by written(): edit's comparison), stats"""

    def __init__(self, sets):
        self.sets = sets
        self.funcs = {}
        self.swap = {}
        self.texts = collections.OrderedDict()
        self.refs = set()
        self.written = {}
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


def _walk(X, e):
    """X's f_<e> walked over X's image, and the tables of its indirect jumps as X's image gives them: a jump that X's
    code no longer resolves has no table (X.jt began as the lift's, and a walk only adds to it: the lift's targets, of
    the code with every switch on, would stay in this version's `switch`)"""
    import a64_lift
    X.funcs[e] = X.walk(e)
    for pc, (kind, _w) in X.funcs[e][0].items():
        if kind[0] == "br":
            targets = X.jump_table(pc, kind[1])
            if targets:
                X.jt[pc] = targets
            else:
                X.jt.pop(pc, None)
    return X.funcs[e]


def _strays(X, e):
    """The transfers of X's f_<e> that the lift writes as a trap: a call of code that is no function, a branch out of
    the function to code that is none"""
    body = X.funcs[e][0]
    out = set()
    for pc, (k, _w) in body.items():
        if k[0] == "bl" and X.callee(k[1]) not in X.entries:
            out.add(pc)
        elif k[0] in ("b", "bcond", "cbz", "tbz") and k[1] not in body and k[1] not in X.entries:
            out.add(pc)
    return out


def _owners(L, pc, but=None):
    """Whether a function other than `but` holds the instruction at pc in its body (an indirect jump in a tail several
    functions share)"""
    return any(pc in body for e, (body, _) in L.funcs.items() if e != but)


def _rewalk(L, img, sets, ks, log):
    """Switches that are off were built in for good as left out (demote): the functions the lift walked over their words
    are walked again without them, and written that way. A jump table is the lift's until the walk without the mod
    reads it again: one in a tail another function shares, which this walk no longer reaches, is read again from the
    image without the mod and kept as it was when that gives nothing"""
    import a64_lift
    left = sets.left_out()
    view = View(img, sets, left)
    words = {a & ~3 for k in ks for a in sets.of[k] if a < sets.code_end}
    X = _viewer(L, img, sets, left, {})
    for pc, targets in list(L.jt.items()):   # (and the jumps whose tables are in bytes they wrote: table_touch)
        kind = a64_lift.classify(L.img.word(pc), pc)
        if kind[0] == "br" and tuple(X.jump_table(pc, kind[1]) or ()) != tuple(targets):
            words.add(pc)
    n = 0
    real = L.img
    L.img = view
    L.__dict__.pop("_preds", None)
    try:
        for e in sorted(e for e, (body, _) in L.funcs.items() if e not in L.hooks and not words.isdisjoint(body)):
            old = {pc: L.jt.pop(pc) for pc, (kind, _w) in L.funcs[e][0].items() if kind[0] == "br" and pc in L.jt}
            L.funcs[e] = L.walk(e)
            for pc, targets in old.items():
                if pc in L.jt or not _owners(L, pc, e):
                    continue   # (read again by this walk, or no function holds the jump any more)
                kind = a64_lift.classify(view.word(pc), pc)
                L.jt[pc] = (L.jump_table(pc, kind[1]) if kind[0] == "br" else None) or targets
            n += 1
    finally:
        L.img = real
        L.__dict__.pop("_preds", None)
    log("exefs: %s left out of the game (off at the build): %d functions translated without %s" % (
        ", ".join(sets.sets[k]["mod"] for k in ks), n, "it" if len(ks) == 1 else "them"))


def table_touch(L, img, sets, cache):
    """A jump table the lift read that is not the same with the switches off: the jump is marked as a word of each
    switch that changes it, so its function gets a version with the table as that state has it. Every indirect jump's
    table is read once more with every switch off (a table is read from data, and through the code around the jump,
    which need not be the jump's own function's); only the jumps that differ there are tried a switch at a time, each
    both ways: alone off, and alone on (two mods that write one table, the lower one over the higher one's bytes).
    Returns how many jumps"""
    import a64_lift
    left = sets.left_out()
    live = sorted(sets.live())
    if not live:
        return 0
    none = _viewer(L, img, sets, frozenset(live) | left, cache)
    jumps = []
    for pc, targets in list(L.jt.items()):
        kind = a64_lift.classify(L.img.word(pc), pc)
        if kind[0] != "br":
            continue
        without = tuple(none.jump_table(pc, kind[1]) or ())
        if without != tuple(targets):
            jumps.append((pc, kind[1], tuple(targets), without))
    n = 0
    for pc, reg, all_on, all_off in jumps:
        before = len(sets.touch.get(pc, ()))
        for k in live:
            off_alone = _viewer(L, img, sets, frozenset({k}) | left, cache)
            on_alone = _viewer(L, img, sets, frozenset(live) - {k} | left, cache)
            if tuple(off_alone.jump_table(pc, reg) or ()) != all_on or tuple(on_alone.jump_table(pc, reg) or ()) != all_off:
                sets.touch[pc].add(k)
        if not sets.touch.get(pc):   # (it differs, and no one switch shows why: every switch's, so no state is wrong)
            sets.touch[pc] |= set(live)
        n += len(sets.touch[pc]) > before
    return n


def analyse(L, img, sets, log=print):
    """{entry: (its switches in order, [(state bits, the lifter view of that state or None when it is the function as
    written)])} for the functions whose code depends on a switch. Two things build switches in for good (as applied
    when their mod is on at the build, left out when it is off), after which the analysis starts again:
    - more than CAP switches touch a function: the ones last in the switches' order (plan's numbers);
    - a version would stop where the function as written does not, at a call or a branch into code the lift has no
      function for (entries() gives the lift the calls of every state's own words; this is for what it cannot see):
      the function's switches. Such a mod then takes a build to switch, as before, and no state traps"""
    while True:
        cache, out, demote, why = {}, {}, [], ""
        left = sets.left_out()
        tables = table_touch(L, img, sets, cache)
        if tables:
            log("exefs: %d jump tables are not the same with a switched mod off: their functions are switched too" % tables)
        words = {pc for pc, ks in sets.touch.items() if ks & sets.live()}
        for e in sorted(e for e, (body, _) in L.funcs.items()
                        if e not in L.hooks and e not in L.plt and not words.isdisjoint(body)):
            mine = sets.touching(L.funcs[e][0])
            while not demote:
                if len(mine) > CAP:
                    demote = sorted(mine)[CAP:]
                    why = "f_%08x is changed by %d mods that could be switched (at most %d)" % (e, len(mine), CAP)
                    break
                ks = sorted(mine)
                versions, more = [], set()
                for bits in range((1 << len(ks)) - 1):   # (every state but all on, which is the function as written)
                    off = frozenset(k for i, k in enumerate(ks) if not bits >> i & 1) | left
                    X = _viewer(L, img, sets, off, cache)
                    if not X.img.in_code(e) or X.img.word(e) == 0:   # (code only with the mod: nothing calls it without)
                        versions.append((bits, None, None))
                        continue
                    _walk(X, e)
                    more = sets.touching(X.funcs[e][0]) - mine
                    if more:
                        break
                    stray = _strays(X, e) - _strays(L, e)
                    if stray:
                        demote = ks
                        why = "f_%08x would stop at main+%X with %s off (code there that is no function of the translation)" % (
                            e, min(stray) - sets.base, " and ".join(sets.sets[k]["mod"] for k in sorted(off - left)))
                        break
                    same = X.funcs[e] == L.funcs[e] and _tables(X, X.funcs[e][0]) == _tables(L, L.funcs[e][0])
                    versions.append((bits, None if same else X, X.funcs[e]))
                if more:
                    mine |= more
                    continue
                if not demote and any(X is not None for _, X, _ in versions):
                    out[e] = (ks, versions)
                break
            if demote:
                break
        if not demote:
            return out
        for k in demote:
            sets.state[k] = "on" if sets.sets[k]["on"] else "off"
            log("exefs: %s: %s is built in for good, its switch takes a build" % (why, sets.sets[k]["mod"]))
        gone = [k for k in demote if sets.state[k] == "off"]
        if gone:
            _rewalk(L, img, sets, gone, log)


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
    C of their other versions, and leaves what the writing needs in L.switch (nx2/chunks.py write: versions). Returns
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
        full = (1 << len(ks)) - 1
        # (the state the mods are in at the build: the function as written, in its chunk or the hot file, at -O2 and in the
        # profile's order there, is this one; with every switch on it is what the lift walked, else that state's version)
        base = sum(1 << i for i, k in enumerate(ks) if sets.sets[k]["on"])
        head = "void f_%08x(" % e
        made = {}      # a version's text -> its name: two states with the same code share one
        emitted, same = {}, set()   # (a state's own text and refs; the states whose code is the one with every switch on)
        for bits, X, walked in versions:
            if X is None:
                if walked is not None:   # (the same code as with every switch on; None: no call comes here in that state)
                    same.add(bits)
                continue
            text, refs = X.emit_function(e, texts)
            if text.count(head) != 1:
                raise SystemExit("exefs_switch: f_%08x's text has no head of its own" % e)
            emitted[bits] = (text, refs)
            sw.stats["instructions"] += len(X.funcs[e][0])
        # (the build's state has code of its own: that text is written as the function (written(), from nx2/chunks.py write),
        # and the lift's own text, every switch on, becomes the version __s<full> here. Else the function as written is the
        # lift's, which is right for the build's state too)
        swap = base != full and base in emitted
        if swap:
            sw.swap[e] = emitted[base]
            made[emitted[base][0]] = None   # (another state with the same code runs the function as written)
        at = base if swap else full
        on_all = "f_%08x__s%d" % (e, full)
        names = []
        for bits in range(full + 1):
            if bits == at:
                continue
            if bits == full or bits in same:
                names.append((bits, on_all if swap else None))
                continue
            if bits not in emitted:
                names.append((bits, None))
                continue
            text, refs = emitted[bits]
            if text not in made:
                made[text] = "f_%08x__s%d" % (e, bits)
                sw.texts[made[text]] = "#define f_%08x %s\n%s#undef f_%08x\n" % (e, made[text], text, e)
                sw.refs |= set(refs)
                sw.stats["versions"] += 1
            names.append((bits, made[text]))
        sw.funcs[e] = (ks, names, at)
    sw.stats["functions"] = len(sw.funcs)
    sw.stats["written_other"] = len(sw.swap)
    live = sorted(sets.live())
    log("exefs: switched at a start: %d mod%s (%s); %d functions have %d more versions (%d instructions); %d of them are "
        "written in the state the mods are in at this build" % (
            len(live), "" if len(live) == 1 else "s", ", ".join(sets.sets[k]["mod"] for k in live) or "none", len(sw.funcs),
            sw.stats["versions"] + len(sw.swap), sw.stats["instructions"], len(sw.swap)))
    return sw


def versions(sw, e):
    """The C names of f_<e>'s other versions: what the function as written calls besides its own callees (nx2/chunks.py
    write adds them to the function's list, so the file that holds it declares them: the line's tail calls, which the
    compile's cut of a giant function moves into a function of their own, nx2/split_giants.py)"""
    return {name for _, name in sw.funcs[e][1] if name}


def written(sw, e, text, refs):
    """(nx2/chunks.py write, for each function the lift writes) The function as written and what it calls: (text, refs).
    A switched function is written in the state its mods are in at the build (install: sw.swap), so the state the player
    runs until a switch is flipped is the one in the chunks and the hot file, at their flags and in the profile's order;
    the lift's own text (every switch on) goes to a64_switch.c as one more version. Every other function as it came"""
    if not sw or e not in sw.funcs:
        return text, refs
    if e in sw.swap:
        name = "f_%08x__s%d" % (e, (1 << len(sw.funcs[e][0])) - 1)
        if text.count("void f_%08x(" % e) != 1:
            raise SystemExit("exefs_switch: f_%08x's text has no head of its own" % e)
        if name not in sw.texts:
            sw.stats["versions"] += 1
        sw.texts[name] = "#define f_%08x %s\n%s#undef f_%08x\n" % (e, name, text, e)
        sw.refs |= set(refs)
        text, refs = sw.swap[e]
    sw.written[e] = text
    return text, set(refs) | versions(sw, e)


def line(sw, e):
    """The line at the top of f_<e> as the lift wrote it: it leaves for another version when the function's switches are
    not in the state the function was written in (install: the mods' state at the build, or every switch on)"""
    ks, names, at = sw.funcs[e]
    number = sw.sets.number()
    state = " | ".join("%s[%d]%s" % (FLAG, number[k], " << %d" % i if i else "") for i, k in enumerate(ks))
    # (a state whose code is the function's own, or that never comes here: no case; the function goes on)
    cases = "".join(" if (_s == %du) { TAILCALL(%s); }" % (bits, name) for bits, name in names if name)
    return "{ extern uint8_t %s[]; const unsigned _s = %s; if (_s != %du) {%s } }\n" % (FLAG, state, at, cases)


# The line and Longshot's own edits of the lifted C (nx2/oot_patches.py) do not meet. Those edits find a function by its
# head, and several put a host call first in it, or match the head with the function's first instruction: with the line
# there already, such a call landed above it (and ran a second time in the version the line left for), or the place was
# not found. So nx2/chunks.py edit_c takes the lines out before its first pass (a lift edited a second time has them) and
# puts them in after its last, right after the head: the edits always see the function as the lift wrote it, and the line
# is the first thing the function does. a64_switch.c records each line, so edit_c needs only the gen folder.
LINE = re.compile(r"^\{ extern uint8_t %s\[\];.*\n" % FLAG, re.M)
NOTE = "/* @line "   # (a64_switch.c: "/* @line f_<addr> <the line> */")
BLOCK = re.compile(r"^#define (f_[0-9a-f]+) (f_[0-9a-f]+__s\d+)\n", re.M)
INCLUDE = '#include "a64.h"\n'


def baked(gen):
    """{plan number: True (built in for good as applied) or False (left out)} for the switches the lift in gen built in for
    good (a64_switch.c's hos_patch_plan); {} without the file or without any"""
    try:
        with open(os.path.join(gen, FILE), encoding="utf-8", newline="") as f:
            text = f.read(1 << 20)   # (the tables come first, after the declarations and the lines)
    except OSError:
        return {}
    count = re.search(r"^const uint32_t hos_patch_plan_count = (\d+);", text, re.M)
    plan = re.search(r"^const uint8_t hos_patch_plan\[\] = \{([^}]*)\};", text, re.M)
    if not count or not plan:
        return {}
    values = [int(x) for x in plan.group(1).split(",") if x.strip()][:int(count.group(1))]
    return {k: v == BUILT_IN for k, v in enumerate(values) if v in (BUILT_IN, LEFT_OUT)}


def rebuilt_for(gen, files):
    """(nx2/make_game.py, before it keeps a translation) [(mod, built in as on)] for each switch the translation in gen built in
    for good as its mod was then, and whose mod is in the other state now: that translation has the mod's state in its code,
    so it is translated again. The lift's key holds no mod's state (which mods are on), so this is the one place a switched
    mod's state needs another translation. files: collect's, the plan made (the numbers are the key's, so they match a kept
    translation's)"""
    out = []
    for k, was in sorted(baked(gen).items()):
        fs = [f for f in files if f.get("switch") == k]
        if fs and bool(fs[0]["on"]) != was:
            out.append((fs[0]["mod"], was))
    return out


_current = None   # (the Switch write() wrote last, in this process: edit compares its functions as written)


def lines(gen):
    """{a switched function's name: its line}, as a64_switch.c in gen records them; {} without the file or without any"""
    try:
        with open(os.path.join(gen, FILE), encoding="utf-8", newline="") as f:
            text = f.read()
    except OSError:
        return {}
    out = {}
    for row in text.splitlines():
        if row.startswith(NOTE) and row.endswith(" */"):
            name, _, rest = row[len(NOTE):-3].partition(" ")
            out[name] = rest + "\n"
    return out


def strip_lines(text):
    """text without the lines (before Longshot's edits look at it)"""
    return LINE.sub("", text) if FLAG in text else text


def add_lines(text, found):
    """text (a file of lifted functions) with each switched function's line right after its head; found: lines(gen)"""
    import lifted_c
    if not found:
        return text
    out, at = [], 0
    for m in lifted_c.HEAD.finditer(text):
        if m.group(1) in found:
            end = text.index("\n", m.end()) + 1
            if not text.startswith(found[m.group(1)], end):
                out += [text[at:end], found[m.group(1)]]
                at = end
    out.append(text[at:])
    return "".join(out)


def files(gen):
    """The paths of a64_switch.c and the a64_switch_<n>.c beside it, in that order; [] without a64_switch.c"""
    try:
        names = os.listdir(gen)
    except OSError:
        return []
    if FILE not in names:
        return []
    more = sorted((n for n in names if VERSION_FILE.fullmatch(n)), key=lambda n: int(VERSION_FILE.fullmatch(n).group(1)))
    return [os.path.join(gen, n) for n in [FILE] + more]


def _found(counts, here):
    """The names of Longshot's edits (nx2/oot_patches.py) a text had: patch_file's counts and output_size_file's places"""
    import oot_patches
    out = {k for k, v in counts.items() if v}
    out |= {"output size place %d of %d" % (i, len(oot_patches.OUT_EDITS)) for i, n in enumerate(here) if n}
    return out


def edit(gen, supported, stepped):
    """(nx2/chunks.py edit_c) Longshot's edits and the page marks in the other versions, each version by itself: the edits
    find the first function with a head and want their places once, and a function with two switches has three other
    versions under one head. Counted nowhere: edit_c's counts are of the game's functions as written, once each.
    stepped: the step divides' hook stayed in (oot_patches.report's rule, both or neither). An edit found in one version of a
    function (or the function as written, when this lift wrote it: written()) and not in another is said: a mod's patch
    changed the code it looks for, so that version runs without it (review of #1036). Returns (the lines to print, each
    output-size place's count over the versions)"""
    import a64_lift
    import oot_patches
    import whole_write
    said, sizes = [], [0] * len(oot_patches.OUT_EDITS)
    seen = collections.defaultdict(list)   # f_<addr> -> [(the version's name, the edits found in it)]
    for path in files(gen):
        with open(path, encoding="utf-8", newline="") as f:
            text = f.read()
        starts = [m.start() for m in BLOCK.finditer(text)]
        if not starts:
            continue
        parts = [text[:starts[0]]]
        for a, b in zip(starts, starts[1:] + [len(text)]):
            fn, name = BLOCK.match(text, a).groups()
            out, counts, rows = oot_patches.patch_file(INCLUDE + text[a:b], name, supported)
            if counts["step sites"] and not stepped:
                out = oot_patches.unpatch_frame_seconds(out)
            out, here, more = oot_patches.output_size_file(out, name)
            sizes = [x + y for x, y in zip(sizes, here)]
            seen[fn].append((name, _found(counts, here)))
            if not os.environ.get("A64_MARK_EACH"):
                out = a64_lift.mark_groups(out, collections.Counter())
            # (an edit declares what it calls right after the include: those lines go below the version's #define, so they
            # are the version's own, and a lift edited a second time finds them there and declares nothing twice)
            first = text[a:text.index("\n", a) + 1]
            at = out.find(first, len(INCLUDE))
            if not out.startswith(INCLUDE) or at < 0:
                raise SystemExit("exefs_switch: %s's text lost its first lines in the edits" % name)
            parts.append(first + out[len(INCLUDE):at] + out[at + len(first):])
            said += rows + more
        new = "".join(parts)
        if new != text:
            whole_write.write_whole(path, new, newline="")
    # (the function as written, as this lift's write() made it, before its edits: the same edits looked for in a copy)
    own = _current if _current is not None and getattr(_current, "gen", None) == gen else None
    for fn in sorted(seen):
        rows = list(seen[fn])
        e = int(fn[2:], 16)
        if own is not None and e in own.written:
            _, counts, _ = oot_patches.patch_file(INCLUDE + own.written[e], fn, supported)
            _, here, _ = oot_patches.output_size_file(INCLUDE + own.written[e], fn)
            rows.insert(0, ("%s as written" % fn, _found(counts, here)))
        every = set().union(*(f for _, f in rows))
        for name, f in rows:
            for what in sorted(every - f):
                said.append("exefs_switch: %s: Longshot's edit %s (nx2/oot_patches.py) is not found in it, as it is in another "
                            "version of %s: a switched mod changes the code it looks for, and in that state the game runs "
                            "without it" % (name, what, fn))
    return said, sizes


def _array(kind, name, values, fmt):
    body = ", ".join(fmt % v for v in values) if values else "0"
    return "const %s %s[] = {%s};\n" % (kind, name, body)


def tables(sw):
    """The C of what the host reads (host/mod_switch.c): what became of each switch of the plan, and the bytes. No mod's
    or file's name and no hash: only what the lift's key covers"""
    sets = sw.sets if sw else None
    live = sorted(sets.live()) if sets else []
    number = sets.number() if sets else {}
    # (each switch of the plan, by its number there: its byte of hos_patch_on[], or what it was built in as for good)
    plan = [number[k] if k in number else LEFT_OUT if sets.state[k] == "off" else BUILT_IN
            for k in range(len(sets.sets))] if sets else []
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
           "const uint32_t hos_patch_plan_count = %d;\n" % len(plan),
           _array("uint8_t", "hos_patch_plan", plan, "%d"),
           "const uint32_t hos_patch_write_count = %d;\n" % len(writes),
           # (each place as an offset from main's guest address, which may lie above 4 GB: the image is far smaller)
           "const uint64_t hos_patch_base = 0x%xull;\n" % (sets.base if sets else 0),
           _array("uint32_t", "hos_patch_write_off", [w[0] - sets.base for w in writes], "0x%xu"),
           _array("uint8_t", "hos_patch_write_byte", [w[1] for w in writes], "%d"),
           _array("uint8_t", "hos_patch_write_set", [w[2] for w in writes], "%d")]
    return "".join(out)


def write(sw, gen):
    """(nx2/lift.py, after the C is written and before it is edited) a64_switch.c: the tables and the lines; and
    a64_switch_<n>.c: the n-th other version of each function (install, written()), so no file holds two versions of one
    function (a giant's versions are compiled side by side, each cut into pieces: nx2/build.py). Written by every lift, with
    no switches too (the host reads the count); a64_switch_<n>.c an earlier lift left and this one does not write go"""
    global _current
    text = "".join(sw.texts.values()) if sw else ""
    names = (set(sw.refs) | set(sw.texts) | {"f_%08x" % e for e in sw.funcs}) if sw else set()
    head = INCLUDE
    if "recomp_sj_setjmp(" in text:
        head += "__attribute__((returns_twice)) int recomp_sj_setjmp(void **slot);\n"
    head += "".join("void %s(Ctx *A64_NOESC);\n" % n for n in sorted(names))
    notes = ""
    if sw:   # (each switched function's line, for nx2/chunks.py edit_c: lines)
        notes = "".join("%sf_%08x %s */\n" % (NOTE, e, line(sw, e).rstrip("\n")) for e in sorted(sw.funcs))
    slots, count = collections.defaultdict(list), collections.Counter()
    for name, version in (sw.texts.items() if sw else ()):
        fn = name.split("__s")[0]
        count[fn] += 1
        slots[count[fn]].append(version)
    path = os.path.join(gen, FILE)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(head + notes + tables(sw))
    for n in sorted(slots):
        with open(os.path.join(gen, "a64_switch_%d.c" % n), "w", encoding="utf-8", newline="\n") as f:
            f.write(head + "".join(slots[n]))
    for old in os.listdir(gen):
        m = VERSION_FILE.fullmatch(old)
        if m and int(m.group(1)) not in slots:
            os.remove(os.path.join(gen, old))
    if sw:
        sw.gen = gen
        _current = sw   # (edit: the functions as written, to look for the same edits in)
    return path
