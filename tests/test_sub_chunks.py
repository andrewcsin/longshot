"""nx2/chunks.py's smaller chunks: besides chunks.txt's boundaries, a chunk starts at the first function at or after each SUB_STRIDE
of guest address (sub_starts). Those depend on the functions' addresses alone, so they stay put however much C each function's
translation is; a function found where none was found before moves at most one of them; they are not saved to chunks.txt.

Two lifts in a row through chunks.write and the lifter's own write(), with made-up functions (TwoLiftTests): with no chunks.txt
the size rule's boundaries are recorded and saved as a lift without the cuts saves them, the next lift keeps them and does not
seed the small chunks from the gen folder, and a lift without the cuts after them (SUB_STRIDE 0: the commit reverted) writes the
chunks a lift without the cuts always wrote (mooki's review of a16d681a). Also from that review: a hot function (A64_HOT_CHUNK) just
before a cut leaves that cut out and every function still in one file, and more than 1000 chunks stops the lift before chunks.txt.

Nothing here runs a compiler or needs the game.

python -I -B tests/test_sub_chunks.py
"""
import collections
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "lift"), str(ROOT / "third_party" / "a64-kit" / "tools")]
spec = importlib.util.spec_from_file_location("chunks_under_test", ROOT / "nx2" / "chunks.py")
try:
    chunks = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(chunks)
except ImportError as e:   # (a64_lift needs the emitter's Python side; the pure functions are what is checked here)
    raise SystemExit("skip: %s" % e)

S = 0x1000


class SubStartsTests(unittest.TestCase):
    def test_the_first_function_past_each_stride(self):
        funcs = [0x80000000, 0x80000400, 0x80001010, 0x80001800, 0x80003004, 0x80003008]
        self.assertEqual(chunks.sub_starts(funcs, S), {0x80001010, 0x80003004})

    def test_a_long_function_spans_strides_without_a_boundary_inside_it(self):
        self.assertEqual(chunks.sub_starts([0x80000000, 0x80000ff0, 0x80005000], S), {0x80005000})

    def test_a_function_found_since_moves_one_boundary_at_most(self):
        before = [0x80000000 + 0x300 * i for i in range(40)]
        after = sorted(before + [0x80004001])
        a, b = chunks.sub_starts(before, S), chunks.sub_starts(after, S)
        self.assertLessEqual(len(a ^ b), 2)   # (one boundary moved: the old one gone, the new one there)

    def test_none_when_the_stride_is_zero_or_nothing_is_there(self):
        self.assertEqual(chunks.sub_starts([0x80000000, 0x80100000], 0), set())
        self.assertEqual(chunks.sub_starts([], S), set())

    def test_chunks_end_at_them_with_the_saved_boundaries(self):
        funcs = {0x80000000: 0, 0x80000800: 0, 0x80001010: 0, 0x80002020: 0, 0x80004000: 0}
        b = chunks.Boundaries(24 << 20, sorted({0x80002020} | chunks.sub_starts(funcs, S)), funcs)
        self.assertEqual(b.ends, {0x80000800, 0x80001010, 0x80002020})   # (the function before each start)

    def test_chunks_end_at_them_with_the_size_rule_when_none_is_saved(self):
        # (no saved boundary: the size rule counts the C since its own last boundary, across the cuts, and records where it
        # starts a chunk; a cut ends a chunk too, and records nothing)
        funcs = {0x80000000 + 0x100 * i: 0 for i in range(10)}
        b = chunks.Boundaries(25, [], funcs, chunks.sub_starts(funcs, 0x400))
        ended = []
        size = 0
        for e in sorted(funcs):
            b.current = e
            size += 10   # (each function's C, as write() adds it)
            if size >= b:
                ended.append(e)
                size = 0
        self.assertEqual(b.cut_ends, {0x80000300, 0x80000700})
        self.assertEqual(ended, [0x80000200, 0x80000300, 0x80000500, 0x80000700, 0x80000800])
        self.assertEqual(b.recorded, [0x80000300, 0x80000600, 0x80000900])   # (every third function: 30 >= 25)

    def test_write_uses_them_and_saves_only_chunks_txts(self):
        src = (ROOT / "nx2" / "chunks.py").read_text(encoding="utf-8")
        body = src[src.index("\ndef write("):src.index("\ndef ", src.index("\ndef write(") + 1)]
        self.assertIn("cuts = sub_starts(L.funcs, SUB_STRIDE)", body)
        self.assertIn("Boundaries(a64_lift.CHUNK_BYTES, starts, L.funcs, cuts)", body)
        self.assertIn("save(img_dir, starts or b.recorded)", body)
        self.assertIn('code_\\d{4,}\\.c', body)   # (the guard: three digits a chunk's name at most)


class Lift:
    """What chunks.write and Lifter.write use of a lifter: the functions, emitted as plain C (tests/test_stale_hot_pieces.py's)"""
    write = chunks.a64_lift.Lifter.write
    _write_table = chunks.a64_lift.Lifter._write_table
    fname = chunks.a64_lift.Lifter.fname

    def __init__(self, addrs):
        self.funcs = {a: ({}, None) for a in addrs}
        self.hooks = {}
        self.stats, self.unhandled, self.ijump = collections.Counter(), collections.Counter(), collections.Counter()

    def emit_function(self, e, texts):
        return "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % e + "c->x[1] = 1;\n" * 40 + "}\n", set()


class TwoLiftTests(unittest.TestCase):
    """Lifts in one work folder, as make_game.py runs them: the chunks a lift writes, and the boundaries it saves"""
    ADDRS = [0x80000010 + 0x40 * i for i in range(200)]   # (~0.5 KB of C each; strides of 0x400: 16 functions, none on an edge)

    def setUp(self):
        env = {k: v for k, v in os.environ.items() if k not in ("A64_HOT_CHUNK", "A64_HOT_FUNCS")}
        env["LONGSHOT_LIFT_JOBS"] = "1"
        for p in (mock.patch.dict(os.environ, env, clear=True), mock.patch.object(chunks.a64_lift, "CHUNK_BYTES", 12000),
                  mock.patch.object(chunks.a64_lift.a64emit, "translate", lambda keys: ([], []))):
            p.start()
            self.addCleanup(p.stop)
        top = tempfile.TemporaryDirectory(prefix="longshot-sub-chunks-")
        self.addCleanup(top.cleanup)
        self.top = Path(top.name)

    def lift(self, work, addrs=None, stride=0x400, rechunk=False):
        """One lift into work: the chunks' first functions (the first chunk's too), each function's chunks, and chunks.txt"""
        gen, img = work / "gen", work / "image"
        with mock.patch.object(chunks, "SUB_STRIDE", stride), contextlib.redirect_stdout(io.StringIO()):
            chunks.write(Lift(addrs or self.ADDRS), str(gen), str(img), rechunk=rechunk, jobs=1)
        firsts, where = [], collections.defaultdict(list)
        for name in sorted(os.listdir(gen)):
            if name.startswith("code_") and name.endswith(".c"):
                found = [int(m.group(1)[2:], 16) for m in chunks.lifted_c.HEAD.finditer((gen / name).read_text())]   # (f_<address>)
                firsts.append(found[0])
                for a in found:
                    where[a].append(name)
        saved = chunks.load(str(img)) if (img / chunks.FILE).exists() else None
        return firsts, where, saved

    def test_the_size_rule_boundaries_are_saved_and_the_small_chunks_are_not(self):
        plain = self.lift(self.top / "plain", stride=0)   # (no cuts: what a lift without them writes and saves)
        work = self.top / "work"
        firsts, where, saved = self.lift(work)
        cuts = chunks.sub_starts(self.ADDRS, 0x400)
        self.assertTrue(plain[2], "the size rule made boundaries")
        self.assertEqual(saved, plain[2], "the first lift saves the size rule's boundaries, as one without the cuts does")
        self.assertEqual(set(firsts[1:]), set(plain[2]) | cuts, "its chunks start at those and at the cuts")
        self.assertEqual(sorted(where), self.ADDRS, "every function in a chunk")
        self.assertEqual(max(len(v) for v in where.values()), 1, "and in one only")
        again = self.lift(work)
        self.assertEqual(again[2], plain[2], "the next lift keeps them, with none of the small chunks' starts")
        self.assertEqual(again[0], firsts, "and writes the same chunks")
        (work / "image" / chunks.FILE).unlink()   # (a gen folder of the small chunks, and no chunks.txt: seeded from it)
        seeded = self.lift(work)
        self.assertEqual(seeded[2], plain[2], "seeded from the gen folder, the cuts are left out")
        self.assertEqual(seeded[0], firsts)

    def test_a_revert_writes_the_chunks_a_lift_without_the_cuts_writes(self):
        plain = self.lift(self.top / "plain", stride=0)
        work = self.top / "work"
        self.lift(work)
        self.lift(work)
        reverted = self.lift(work, stride=0)   # (the cuts gone, in the folder the two lifts left)
        self.assertEqual(reverted[0], plain[0], "the same chunks as a lift that never had the cuts")
        self.assertEqual(reverted[2], plain[2])

    def test_a_function_found_before_a_cut_moves_the_cut_and_saves_nothing_new(self):
        work = self.top / "work"
        firsts, _, saved = self.lift(work)
        cut = sorted(chunks.sub_starts(self.ADDRS, 0x400))[3]
        found = cut - cut % 0x400 + 8   # (past the stride's edge, before the function that was the first there)
        self.assertTrue(found < cut and found not in self.ADDRS)
        more = sorted(self.ADDRS + [found])
        after, where, again = self.lift(work, more)
        self.assertEqual(again, saved, "chunks.txt as it was")
        self.assertIn(found, after, "the new function starts the cut's chunk")
        self.assertNotIn(cut, after, "and the old first function no longer does")
        self.assertEqual(sorted(where), more)

    def test_an_old_lift_without_chunks_txt_is_seeded_as_before(self):
        # (a gen folder of a lift without the cuts, and no chunks.txt: its chunks' starts are its boundaries, kept, as main does)
        work = self.top / "work"
        old = self.lift(work, stride=0)
        (work / "image" / chunks.FILE).unlink()
        firsts, _, saved = self.lift(work)
        self.assertEqual(saved, old[2])
        self.assertEqual(set(firsts[1:]), set(old[2]) | chunks.sub_starts(self.ADDRS, 0x400))

    def test_an_empty_chunks_txt_is_kept_not_seeded(self):
        work = self.top / "work"
        few = self.ADDRS[:20]   # (~10 KB of C: under the size rule's 12000, so it records no boundary)
        firsts, _, saved = self.lift(work, few)
        self.assertEqual(saved, [], "an empty chunks.txt")
        self.assertGreater(len(firsts), 1, "the cuts made chunks")
        again = self.lift(work, few)
        self.assertEqual(again[2], [], "the next lift does not seed the small chunks into it")

    def test_a_hot_function_just_before_a_cut_leaves_that_cut_out(self):
        # (A64_HOT_CHUNK: write() moves a hot function to code_hot.c and asks no chunk-end test after it, so a cut whose function
        # before it is hot is not taken: its chunk runs on into the next, a larger chunk, as a saved boundary there does on main)
        cut = sorted(chunks.sub_starts(self.ADDRS, 0x400))[3]
        hot = self.ADDRS[self.ADDRS.index(cut) - 1]
        listed = self.top / "hot_funcs.txt"
        listed.write_text("f_%08x\n" % hot)
        with mock.patch.dict(os.environ, {"A64_HOT_CHUNK": "1", "A64_HOT_FUNCS": str(listed)}):
            plain = self.lift(self.top / "plain", stride=0)
            work = self.top / "work"
            firsts, where, saved = self.lift(work)
            again = self.lift(work)
        self.assertEqual(where[hot], ["code_hot.c"], "the hot function in code_hot.c alone")
        self.assertEqual(sorted(where), self.ADDRS, "every function in a file")
        self.assertEqual(max(len(v) for v in where.values()), 1, "and in one only")
        numbered = firsts[:-1]   # (code_hot.c's sorts last)
        self.assertNotIn(cut, plain[2])
        self.assertNotIn(cut, numbered, "the cut after the hot function is not taken")
        self.assertEqual(set(numbered[1:]), (set(plain[2]) | chunks.sub_starts(self.ADDRS, 0x400)) - {cut}, "the others are")
        self.assertEqual(saved, plain[2], "chunks.txt as a lift without the cuts saves it")
        self.assertEqual(again[0], firsts, "and the next lift writes the same chunks")
        self.assertEqual(again[2], saved)

    def test_more_than_a_thousand_chunks_stops_the_lift_before_chunks_txt(self):
        # (split_big, split_hot and build.py match three-digit chunk names: a code_1000.c would be left out of the build)
        many = [0x80000010 + 0x40 * i for i in range(1005)]
        work = self.top / "work"
        with self.assertRaises(SystemExit) as stop:
            self.lift(work, many, stride=0x40)   # (a cut at every function: 1005 chunks)
        self.assertIn("more than 1000 chunks", str(stop.exception))
        self.assertFalse((work / "image" / chunks.FILE).exists(), "nothing saved")
        firsts, where, _ = self.lift(work, many, stride=0x400)   # (a stride that fits: the lift goes on in the same folder)
        self.assertEqual(sorted(where), many)
        self.assertEqual(max(len(v) for v in where.values()), 1)

    def test_the_stride_makes_chunks_of_a_few_mb(self):
        # (~14.8 bytes of C a guest byte, measured on the game's lift: 2-6 MB a chunk, and under a thousand chunks for 88 MB)
        self.assertTrue(2 << 20 <= chunks.SUB_STRIDE * 14.8 <= 6 << 20)
        self.assertLess(88 * (1 << 20) // chunks.SUB_STRIDE, 900)


if __name__ == "__main__":
    raise SystemExit(unittest.main(verbosity=1))
