"""A mod's hook entered with BL that goes back with B: the B made a return where that is safe (nx2/exefs_patches.py,
make_returns), a note where it is not.

The lift makes BL a C call and RET a C return, and a B to code that is no function start a goto. A hook written as
`bl hook` over a game instruction that comes back with `b <the call's next instruction>` is a return on the console; lifted,
the hook's C function runs the rest of its caller inside the call (the caller's epilogue included) and then returns into
the caller, which runs that rest again with its frame gone. Another recompiled build writes every patched B to the next
instruction of a patched BL as RET; that also catches a routine ENTERED with a B that goes back there, whose B is right as
it is (a RET would leave the caller). Ours rewrites a B only when the hook's routine is entered from that one call alone.

A made-up main (no game bytes): .text 0x0-0x1800, padding to .rodata at 0x2000, .data with a MOD0 at 0x2800. Game code:
F (0x100: add, add, add, ret; the call is written over F+4, so the way back is F+8), G (0x200, a function the hook
calls), K (0x400, a function the game calls from 0x500), H (0x300) and P (0x600) for other patches. The hook T sits in
the padding (0x1900): stp x29, x30; bl G; ldp x29, x30; b F+8.

Made a return: the classic hook; a hook with two ways back (both).
Left, with a note: T also entered by a B from elsewhere, by a second BL, by the game's own BL (a hook written over a game
function), by the instruction above it falling through, by a pointer the dynamic linker makes (a relocation's addend), by
an ADR, an unwind start inside it; a hook that runs the game's code on its way, or goes back through it; the way back as
CBNZ (and the B beside it still made a return).
Untouched, no note: a routine entered with B that goes back to F+8 (the other build's rule would break it); a BL into
the game's code; a hook that returns with RET.
Lifted (a64-kit's Lifter over nx2/image.py's EdenImage, as the build does): without the rewrite T's C function holds F's
rest and F's RET (the fault); with it T ends in its own return and F's rest is F's alone.

python -I -B tests/test_exefs_bl_return.py
"""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)
import a64_lift  # noqa: E402
import lift_fixes  # noqa: E402
import exefs_patches as ep  # noqa: E402
import image as eden_image  # noqa: E402

BID = "00112233445566778899aabbccddeeff00112233"
BASE = eden_image.CODE_39BIT
TEXT_END, RODATA = 0x1800, 0x2000
F, G, H, K, P = 0x100, 0x200, 0x300, 0x400, 0x600
S, R = F + 4, F + 8        # the call written over F+4, its next instruction
T, T2, C2 = 0x1900, 0x1980, 0x1a00
RET, NOP = 0xD65F03C0, 0xD503201F
STP, LDP = 0xA9BF7BFD, 0xA8C17BFD   # stp x29, x30, [sp, #-16]! / ldp x29, x30, [sp], #16


def add_x0(n):
    return 0x91000000 | (n << 10)


def b(pc, t):
    return 0x14000000 | (((t - pc) >> 2) & 0x3FFFFFF)


def bl(pc, t):
    return 0x94000000 | (((t - pc) >> 2) & 0x3FFFFFF)


def cbnz_x0(pc, t):
    return 0xB5000000 | ((((t - pc) >> 2) & 0x7FFFF) << 5)


def cbz_x0(pc, t):
    return 0xB4000000 | ((((t - pc) >> 2) & 0x7FFFF) << 5)


def adr_x0(pc, t):
    d = t - pc
    return 0x10000000 | ((d & 3) << 29) | (((d >> 2) & 0x7FFFF) << 5)


GAME = {F: add_x0(1), F + 4: add_x0(2), F + 8: add_x0(3), F + 12: RET,
        G: add_x0(4), G + 4: RET,
        H: add_x0(5), H + 4: RET,
        K: add_x0(6), K + 4: RET, 0x500: bl(0x500, K), 0x504: RET,
        P: add_x0(7), P + 4: RET,
        0x700: add_x0(11), 0x704: b(0x704, R)}   # (game code that goes to F+8: for a hook that runs it)

HOOK = {S: bl(S, T), T: STP, T + 4: bl(T + 4, G), T + 8: LDP, T + 12: b(T + 12, R)}


class FakeMain:
    """main as nso.Nso has it, as much of it as exefs_patches.Main, nx2/image.py and a64-kit's image read"""

    def __init__(self, starts=(), relative=()):
        self.name = "main"
        self.build_id = BID
        self.image = bytearray(0x3000)
        for off, w in GAME.items():
            struct.pack_into("<I", self.image, off, w)
        self.segments = [(0, TEXT_END, ".text"), (RODATA, 0x400, ".rodata"), (0x2800, 0x800, ".data")]
        self.bss_size = 0
        self.mod0 = 0x2800
        self.image[0x2800:0x2808] = b"MOD0" + struct.pack("<i", 0x10)   # (.dynamic at 0x2810: empty)
        self.dynamic = {}
        self.relocs = [{"offset": 0x2c00 + 8 * i, "type": "RELATIVE", "addend": a} for i, a in enumerate(relative)]
        self.symbols = []
        self.eh_funcs = [F, G, H, K, P] + list(starts)

    def code_range(self):
        moff, size, _ = self.segments[0]
        return moff, moff + size


def as_file(words, mod="m", name="a.ips"):
    """A file entry as collect() makes it, from {offset: word}"""
    writes = {}
    for off, w in words.items():
        for i, byte in enumerate(struct.pack("<I", w)):
            writes[off + i] = byte
    kind, note, keep = ep.Main(FakeMain()).classify(writes)
    return {"mod": mod, "file": name, "hash": "0", "kind": kind, "note": note, "on": True,
            "writes": [[o, keep[o]] for o in sorted(keep)]}


def run(*patches, **main_args):
    """make_returns over files made from the patches ({offset: word} each, in the list's order): (files, words written by
    the last file at each offset, log lines)"""
    main = ep.Main(FakeMain(**main_args))
    files = [as_file(p, name="%d.ips" % i) for i, p in enumerate(patches)]
    lines = []
    made = ep.make_returns(main, files, log=lines.append)
    image = bytearray(main.image)
    for f in files:
        for off, byte in f["writes"]:
            image[off] = byte
    word = lambda pc: struct.unpack_from("<I", image, pc)[0]
    return files, word, lines, made


class Rewrite(unittest.TestCase):
    def test_classic_hook(self):
        files, word, lines, made = run(HOOK)
        self.assertEqual(made, 1)
        self.assertEqual(word(T + 12), RET)
        self.assertEqual(word(S), HOOK[S])                      # (the call itself stays)
        self.assertEqual(files[0]["note"], "the branch at main+%X back to the call at main+%X made a return" % (T + 12, S))
        self.assertEqual(len(lines), 1)

    def test_two_ways_back(self):
        hook = dict(HOOK)
        hook[T + 4] = cbz_x0(T + 4, T2)
        hook.update({T2: add_x0(8), T2 + 4: b(T2 + 4, R)})
        files, word, _, made = run(hook)
        self.assertEqual(made, 2)
        self.assertEqual((word(T + 12), word(T2 + 4)), (RET, RET))

    def test_the_later_file_gets_it(self):
        """the B is rewritten in the writes of the file that wrote it, here the second of two"""
        first = {S: HOOK[S], T: STP, T + 4: HOOK[T + 4], T + 8: LDP, T + 12: NOP}
        files, word, _, made = run(first, {T + 12: HOOK[T + 12]})
        self.assertEqual(made, 1)
        self.assertEqual(word(T + 12), RET)
        self.assertEqual(dict(map(tuple, files[0]["writes"]))[T + 12], NOP & 0xFF)   # (the first file's own bytes stay)
        self.assertEqual(dict(map(tuple, files[1]["writes"]))[T + 12], RET & 0xFF)
        self.assertEqual(files[0]["note"], "")
        self.assertIn("made a return", files[1]["note"])


class LeftWithANote(unittest.TestCase):
    def check_left(self, *patches, **main_args):
        files, word, lines, made = run(*patches, **main_args)
        self.assertEqual(made, 0)
        self.assertEqual(word(T + 12), HOOK[T + 12], "the B was rewritten")
        self.assertIn("left as it is, it may not run as on the console", files[0]["note"])
        self.assertEqual(len(lines), 1)

    def test_entered_by_a_b_too(self):
        self.check_left({**HOOK, H: b(H, T)})

    def test_a_second_call(self):
        self.check_left({**HOOK, H: bl(H, T)})

    def test_the_games_own_call(self):
        """a hook written over the game function K, which the game calls from 0x500"""
        hook = {S: bl(S, K), K: STP, K + 4: bl(K + 4, G), K + 8: LDP, K + 12: b(K + 12, R)}
        files, word, lines, made = run(hook)
        self.assertEqual((made, word(K + 12)), (0, hook[K + 12]))
        self.assertIn("may not run as on the console", files[0]["note"])

    def test_code_above_falls_into_it(self):
        self.check_left({**HOOK, T - 4: add_x0(9)})

    def test_a_pointer_to_it(self):
        self.check_left(HOOK, relative=[T])

    def test_an_unwind_start_inside_it(self):
        self.check_left(HOOK, starts=[T + 8])

    def test_its_address_taken(self):
        self.check_left({**HOOK, P: adr_x0(P, T)})

    def test_it_runs_the_games_code(self):
        """a branch of the hook into the game's code, which goes on to F+8 by itself"""
        hook = dict(HOOK)
        hook[T + 4] = cbz_x0(T + 4, G)
        files, word, lines, made = run(hook)
        self.assertEqual((made, word(T + 12)), (0, HOOK[T + 12]))
        self.assertIn("main+%X goes back to the call at main+%X and its routine runs code the patches did not write"
                      % (T + 12, S), files[0]["note"])

    def test_its_way_back_is_the_games_code(self):
        """the hook ends with a B into game code that goes back: the note is in the call's file, nothing is written"""
        hook = {S: bl(S, T), T: STP, T + 4: LDP, T + 8: b(T + 8, 0x700)}
        files, word, lines, made = run(hook)
        self.assertEqual((made, word(0x704)), (0, GAME[0x704]))
        self.assertIn("main+704 goes back to the call at main+%X and its routine runs code the patches did not write" % S,
                      files[0]["note"])

    def test_a_conditional_way_back(self):
        hook = dict(HOOK)
        hook[T + 8] = cbnz_x0(T + 8, R)
        hook[T + 12] = LDP
        hook[T + 16] = b(T + 16, R)
        files, word, lines, made = run(hook)
        self.assertEqual(made, 1)                               # (the B: safe)
        self.assertEqual((word(T + 8), word(T + 16)), (hook[T + 8], RET))
        self.assertIn("main+%X goes back to the call at main+%X and the way back is conditional" % (T + 8, S), files[0]["note"])
        self.assertEqual(len(lines), 2)


class Untouched(unittest.TestCase):
    def check_untouched(self, patch):
        files, word, lines, made = run(patch)
        self.assertEqual((made, lines, files[0]["note"]), (0, [], ""))
        for off, w in patch.items():
            self.assertEqual(word(off), w)

    def test_a_routine_entered_with_b(self):
        """F's first instruction goes to C2, which goes back over the call to F+8: a B that is right as it is. The call at
        F+4 is a plain hook that returns with RET. The other build's rule (any patched B to a patched BL's next
        instruction) would make C2's B a RET and leave F from there"""
        self.check_untouched({F: b(F, C2), C2: add_x0(9), C2 + 4: b(C2 + 4, R),
                              S: bl(S, T), T: add_x0(10), T + 4: RET})

    def test_a_call_into_the_game(self):
        self.check_untouched({S: bl(S, G), T: b(T, R)})

    def test_a_hook_that_returns(self):
        self.check_untouched({S: bl(S, T), T: STP, T + 4: bl(T + 4, G), T + 8: LDP, T + 12: RET})


def lifted(files):
    """a64-kit's Lifter over nx2/image.py's EdenImage of the made-up main with the files applied as the lift applies them"""
    with tempfile.TemporaryDirectory(prefix="exefs-bl-return-") as tmp:
        path = os.path.join(tmp, "p.json")
        with open(path, "w", encoding="utf-8") as o:
            json.dump(files, o)
        load, old = eden_image.nso.load_exefs, os.environ.get(ep.ENV)
        eden_image.nso.load_exefs = lambda _path: [FakeMain()]
        os.environ[ep.ENV] = path
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                img = eden_image.EdenImage("(made up)")
        finally:
            eden_image.nso.load_exefs = load
            if old is None:
                del os.environ[ep.ENV]
            else:
                os.environ[ep.ENV] = old
    L = a64_lift.Lifter(img)
    L.discover()
    texts = {w: ("    /* op %08x */" % w, 0) for w in list(GAME.values()) + list(HOOK.values()) + [RET]
             if not a64_lift.classify(w, 0)[0] in ("b", "bl", "bcond", "cbz", "tbz", "ret")}
    return L, lambda e: L.emit_function(BASE + e, texts)[0]


class Lifted(unittest.TestCase):
    def test_before_the_hook_runs_its_callers_rest(self):
        L, emit = lifted([as_file(HOOK)])
        body = L.funcs[BASE + T][0]
        self.assertIn(BASE + R, body)                           # F's rest inside T's function: the fault
        self.assertIn("goto L_%08x;" % (BASE + R), emit(T))

    def test_after_the_hook_returns(self):
        files = [as_file(HOOK)]
        ep.make_returns(ep.Main(FakeMain()), files, log=lambda *_: None)
        L, emit = lifted(files)
        self.assertEqual(sorted(L.funcs[BASE + T][0]), [BASE + T + 4 * i for i in range(4)])
        text = emit(T)
        self.assertNotIn("L_%08x" % (BASE + R), text)
        self.assertEqual(text.count("return;"), 1)
        self.assertIn(BASE + R, L.funcs[BASE + F][0])
        self.assertIn("f_%08x(c);" % (BASE + T), emit(F))         # (F calls T and goes on at F+8 itself)


lift_fixes.install()   # (as nx2/lift.py does at its start)

if __name__ == "__main__":
    unittest.main()
