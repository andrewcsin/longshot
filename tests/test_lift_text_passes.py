"""(longshot) The two text passes of a64-kit's emit that had no check of their own: the frame stores and the dead flag stores.

emit_function rewrites the C suyu's translator writes in two more places (milestone C4 of the wiki's CPU rework plan: every
pass over the emitted C has a game-free check):
  - frame_stores: in a function whose every write of x29 is the frame setup (x29 = sp + imm) or its restore from the stack
    (fp_is_frame), a store through x29 is a store to the stack, so it takes the unmarked _sp form: no page mark for the
    renderer. A function that uses x29 as an ordinary register keeps its marked stores;
  - drop_flag_stores: the NZCV writes the flag liveness found dead are dropped, and nothing else: not a write of a live
    flag, not a comparison of a flag.
This checks both on texts in suyu's own shapes, and frame_stores through emit_function on made-up functions, game-free and
without a compiler.

    python -I -B tests/test_lift_text_passes.py
"""
import collections
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "third_party", "a64-kit", "lift"))
sys.path.insert(0, os.path.join(ROOT, "third_party", "a64-kit", "tools"))
for name in ("A64_MARK_FRAME", "A64_KEEP_FLAGS", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_FASTFP"):
    os.environ.pop(name, None)
import a64_lift  # noqa: E402

SETUP = "{ uint64_t _a=c->x[31], _b=16ULL; uint64_t _r=_a+_b; c->x[29]=_r; }"
RESTORE = "{ uint64_t _b=c->x[31]; int64_t _o=32; { uint64_t _p0,_p1; recomp_ldp64(c,_b+_o,&_p0,&_p1); c->x[29]=_p0; c->x[30]=_p1; }"
FP_ST = "recomp_store64(c,c->x[29] + -8,c->x[0]); A64_MARK(c->x[29] + -8, 8);"
FP_ST_PRE = "{ uint64_t _b=c->x[29]; int64_t _o=-16; recomp_store32(_b+_o,c->x[1]); }"
FP_STP = "recomp_stp64(c,(c->x[29]+16ULL),c->x[2],c->x[3]);"
OTHER_ST = "recomp_store64(c,c->x[28] + 8,c->x[0]);"
LOAD = "c->x[4] = recomp_load64(c,c->x[29] + -8);"


def fail(msg):
    raise SystemExit("lift text passes: " + msg)


def check_fp_is_frame():
    for text, want in ((LOAD, True), (SETUP, True), (RESTORE + " }", True), (SETUP + " " + FP_ST, True),
                       ("c->x[29] = c->x[0];", False), ("{ uint64_t *_p = &c->x[29]; *_p = 0; }", False),
                       (SETUP + " c->x[29] = c->x[1] + 4;", False)):
        if a64_lift.fp_is_frame(text) != want:
            fail("fp_is_frame(%r) is %s, wanted %s" % (text, not want, want))
    print("ok   fp_is_frame: no write of x29, the frame setup and its restore are the frame; any other write is not")


def check_frame_stores():
    got = a64_lift.frame_stores(FP_ST)
    if "recomp_store64_sp(c,c->x[29]" not in got or "recomp_store64(c," in got:
        fail("a store through x29 did not take the _sp form: %r" % got)
    got = a64_lift.frame_stores(FP_ST_PRE)
    if "recomp_store32_sp(_b+_o" not in got:
        fail("a store through _b = x29 did not take the _sp form: %r" % got)
    got = a64_lift.frame_stores(FP_STP)
    if "recomp_stp64_sp(c,(c->x[29]" not in got:
        fail("a pair store through x29 did not take the _sp form: %r" % got)
    for text in (OTHER_ST, LOAD):
        if a64_lift.frame_stores(text) != text:
            fail("frame_stores changed %r, which stores through another register or loads: %r" % (text, a64_lift.frame_stores(text)))
    print("ok   frame_stores: stores through x29 (direct, _b and pairs) take the _sp form; others' and loads are left as they are")


def emit(texts_by_pc):
    """a made-up function at 0x1000 from (pc: C text) ops and a return, emitted by the kit's emit_function"""
    L = object.__new__(a64_lift.Lifter)
    L.names, L.plt, L.no_local, L.after, L.jt, L.devirt = {}, {}, set(), {}, {}, {}
    L.entries, L.comments, L.setjmp_owner = set(), False, {}
    L.stats, L.unhandled, L.ijump = collections.Counter(), collections.Counter(), collections.Counter()
    body, texts = {}, {}
    for i, text in enumerate(texts_by_pc):
        w = 0x0b000000 + i
        body[0x1000 + 4 * i] = (("op",), w)
        texts[w] = (text, 0)
    body[0x1000 + 4 * len(texts_by_pc)] = (("ret",), 0xd65f03c0)
    L.funcs = {0x1000: (body, set())}
    os.environ["A64_KEEP_FLAGS"] = "1"
    try:
        return a64_lift.Lifter.emit_function(L, 0x1000, texts)[0]
    finally:
        os.environ.pop("A64_KEEP_FLAGS", None)


def check_through_emit():
    text = emit([SETUP, FP_ST])
    if "recomp_store64_sp(c,c->x[29]" not in text:
        fail("a function whose x29 is its frame pointer kept the marked store through x29:\n" + text)
    text = emit(["c->x[29] = c->x[5];", FP_ST])
    if "recomp_store64(c,c->x[29]" not in text or "_sp(" in text:
        fail("a function that uses x29 as an ordinary register lost its marked store:\n" + text)
    os.environ["A64_MARK_FRAME"] = "1"
    try:
        text = emit([SETUP, FP_ST])
    finally:
        os.environ.pop("A64_MARK_FRAME", None)
    if "_sp(" in text:
        fail("A64_MARK_FRAME=1 still gave the frame store the _sp form:\n" + text)
    print("ok   through emit_function: a frame pointer's stores lose their marks, an ordinary x29's keep them, and "
          "A64_MARK_FRAME keeps them all")


def check_drop_flag_stores():
    text = "{ uint64_t _r = c->x[0] - c->x[1]; c->n = _r >> 63; c->z = _r == 0; c->c = c->x[0] >= c->x[1]; c->v = 0; }"
    n, z, c, v = (a64_lift.FLAG_BIT[f] for f in "nzcv")
    got = a64_lift.drop_flag_stores(text, n | v)
    if "c->n =" in got or "c->v =" in got or "c->z = _r == 0;" not in got or "c->c = c->x[0] >= c->x[1];" not in got:
        fail("N and V dead: %r" % got)
    if a64_lift.drop_flag_stores(text, 0) != text:
        fail("nothing dead, but the text changed: %r" % a64_lift.drop_flag_stores(text, 0))
    cmp = "if (c->z == 0) { c->x[2] = 1; }"
    if a64_lift.drop_flag_stores(cmp, n | z | c | v) != cmp:
        fail("a comparison of a flag was dropped: %r" % a64_lift.drop_flag_stores(cmp, n | z | c | v))
    print("ok   drop_flag_stores: the dead flags' writes go, live ones and comparisons stay")


def main():
    check_fp_is_frame()
    check_frame_stores()
    check_through_emit()
    check_drop_flag_stores()
    print("lift text passes: ok")


if __name__ == "__main__":
    main()
