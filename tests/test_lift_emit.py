"""(longshot) nx2/emit.py's copy of a64-kit's Lifter.emit_function stays the kit's, and what Longshot adds to it goes in the
order nx2/emit.py writes down.

Longshot adds to the kit's emit_function in four places (fast float runs, a function's entry label and goto, a host hook's
call, interrupt polls). The kit stays as it was imported (CONTRIBUTING.md), so nx2/emit.py holds one copy of the method with
the run gathering's lines added, each tagged "# (emit)", and the modules register into it. This checks, game-free and without
a compiler:
  - the copy with its tagged lines taken out is the kit's method, line for line (dedented one level: a module function there),
    so a change to the kit's emit_function that the copy did not follow fails here;
  - the copy names the a64-kit tree it was taken from (KIT_TREE), and that is still the tree-sha256 in
    third_party/a64-kit/PROVENANCE.md: an a64-kit refresh fails here until the copy is compared with it again and KIT_TREE
    moved on;
  - run over a made-up function (hand-written instruction texts on a lifter with no translator), with A64_FASTFP=0 the copy
    writes exactly what the kit's method writes, with comments and without; with it on, a run of 8 vector multiplies is one
    region (its fast and exact copies, counted in the stats), a label in the middle of the run cuts it (the labelled
    instruction joins neither side), a run of 7 stays as the kit writes it, and an instruction with code after it (a game
    patch) is not joined;
  - with nx2/lift_fixes.py, nx2/entry_hooks.py and nx2/poll.py registered, a made-up function with code below its entry, a
    host hook and loops is written as the wrappers they replaced wrote it (the kit's method, then lift_fixes' goto after the
    head, then entry_hooks' call after the head, then poll's pass over the text), whatever order they are registered in; and
    a name that is in no order is refused;
  - with nx2/guest_locals.py installed (its texts and localize hooks), a made-up function that uses two registers and the
    flags is written as the kit's own method writes it with the defaults guest_locals sets (so emit asks a64_lift's
    local_regs when it writes a function, not the one it imported), with register and flag locals; one in no_local, and
    one the game's patches would change (counted once), keeps the context; the localize hook is told the function it
    writes; and emit.fingerprint() names both hooks, which the lift's new processes compare.

It has teeth (each by hand, then restored, 2026-11-17): a line of the copy changed without the tag, the tag dropped from an
added line, KIT_TREE one digit off, and emit.HEAD_ORDER's two names swapped each fail it. The guest-locals part (in memory,
2026-11-19): emit's local_regs answering 0 as the imported one would, and a localize hook that ignores no_local, each fail it.

    python -I -B tests/test_lift_emit.py
"""
import ast
import collections
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
sys.path.insert(0, os.path.join(KIT, "lift"))
sys.path.insert(0, os.path.join(KIT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
for name in ("A64_FASTFP", "A64_FASTFP_MIN", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_KEEP_FLAGS", "A64_MARK_FRAME",
             "A64_HOT_FUNCS"):
    os.environ.pop(name, None)
import a64_lift  # noqa: E402
import emit  # noqa: E402

TAG = "# (emit)"
KIT_EMIT = a64_lift.Lifter.emit_function   # (the kit's: nothing installed nx2/emit.py in this process yet)


def fail(msg):
    raise SystemExit("lift emit: " + msg)


def source_of(path, owner, name):
    """The source lines of function `name` (a method of class `owner`, or a module function when owner is None)"""
    text = open(path, encoding="utf-8").read()
    tree = ast.parse(text)
    nodes = tree.body
    if owner:
        nodes = next(n for n in nodes if isinstance(n, ast.ClassDef) and n.name == owner).body
    fn = next(n for n in nodes if isinstance(n, ast.FunctionDef) and n.name == name)
    lines = text.split("\n")[fn.lineno - 1:fn.end_lineno]
    return textwrap.dedent("\n".join(lines)).split("\n")


def check_text():
    kit = source_of(os.path.join(KIT, "lift", "a64_lift.py"), "Lifter", "emit_function")
    copy = source_of(os.path.join(ROOT, "nx2", "emit.py"), None, "emit_function")
    tagged = [l for l in copy if l.rstrip().endswith(TAG)]
    if len(tagged) < 20:
        fail("only %d lines of the copy are tagged %r: the run gathering is not where this check looks" % (len(tagged), TAG))
    plain = [l for l in copy if not l.rstrip().endswith(TAG)]
    if plain != kit:
        for n, (a, b) in enumerate(zip(plain, kit)):
            if a != b:
                fail("nx2/emit.py's emit_function is not a64-kit's apart from its %s lines, from line %d of the kit's:\n"
                     "  copy: %s\n  kit:  %s" % (TAG, n + 1, a, b))
        fail("nx2/emit.py's emit_function and a64-kit's differ in length (%d and %d lines, the tagged ones left out)"
             % (len(plain), len(kit)))
    print("ok   the copy is the kit's emit_function (%d lines) with %d tagged lines" % (len(kit), len(tagged)))


def check_tree():
    note = open(os.path.join(KIT, "PROVENANCE.md"), encoding="utf-8").read()
    tree = re.search(r"^tree-sha256: ([0-9a-f]{64})\s*$", note, re.M).group(1)
    if emit.KIT_TREE != tree:
        fail("a64-kit's tree is %s now, the copy was taken at %s: compare nx2/emit.py's emit_function with the kit's again "
             "and move KIT_TREE on" % (tree, emit.KIT_TREE))
    print("ok   the copy names a64-kit's tree %s..." % tree[:12])


def lifter(comments):
    L = object.__new__(a64_lift.Lifter)
    L.names, L.plt, L.no_local, L.after, L.jt, L.devirt = {}, {}, set(), {}, {}, {}
    L.entries, L.comments, L.setjmp_owner = set(), comments, {}
    L.stats, L.unhandled, L.ijump = collections.Counter(), collections.Counter(), collections.Counter()
    return L


# ---- the copy run over a made-up function, fast float runs ----
MUL = "a64_vfpx_mul32(c,c->vreg[%d],c->vreg[1],c->vreg[2],4);"


def function(L, n_mul, label_at=None, after_at=None):
    """A function at 0x1000: n_mul vector multiplies, an integer add, a return; the instruction texts by word"""
    e = 0x1000
    body, texts, labels = {}, {}, set()
    words = [0x0e000000 + i for i in range(n_mul)] + [0x0b000000]
    for i, w in enumerate(words):
        pc = e + 4 * i
        body[pc] = (("op",), w)
        texts[(w, pc) if a64_lift.pc_relative(w) else w] = (MUL % (3 + i % 4) if i < n_mul else "c->x[5] = c->x[5] + 1;", 0)
    body[e + 4 * len(words)] = (("ret",), 0xd65f03c0)
    if label_at is not None:
        labels.add(e + 4 * label_at)
    if after_at is not None:
        L.after[e + 4 * after_at] = "/* a patch */"
    L.funcs = {e: (body, labels)}
    return e, texts


def run_emit(fn, comments, mode, **kw):
    os.environ["A64_FASTFP"] = mode
    L = lifter(comments)
    e, texts = function(L, **kw)
    text, _ = fn(L, e, texts)
    return text, L.stats


def check_run():
    import fastfp
    fastfp.install()
    installed = a64_lift.Lifter.emit_function
    if installed is not emit.emit:
        fail("fastfp.install() left a64_lift.Lifter.emit_function as %r, not nx2/emit.py's emit" % installed)
    for comments in (False, True):
        for kw in ({"n_mul": 12}, {"n_mul": 12, "label_at": 5}, {"n_mul": 3}):
            want, _ = run_emit(KIT_EMIT, comments, "0", **kw)
            got, stats = run_emit(installed, comments, "0", **kw)
            if got != want:
                fail("A64_FASTFP=0, %s, comments %s: the copy wrote\n%s\nthe kit\n%s" % (kw, comments, got, want))
            if stats.get("ff_regions"):
                fail("A64_FASTFP=0 made regions")
    text, stats = run_emit(installed, True, "1", n_mul=12)
    if stats.get("ff_regions") != 1 or stats.get("ff_ops") != 12 or text.count("A64_FF_ON(c)") != 1:
        fail("12 multiplies in a row: %s regions of %s ops, not one of 12:\n%s" % (stats.get("ff_regions"), stats.get("ff_ops"), text))
    if text.count("a64_ff_vmul32(") != 12 or text.count("a64_vfpx_mul32(") != 12 or "/* 00001004: 0e000001 */" not in text:
        fail("the region does not hold the fast and the exact copy of every multiply, with their comments:\n" + text)
    if text.index("A64_FF_ON(c)") > text.index("c->x[5] = c->x[5] + 1;"):
        fail("the integer add after the run went before the region")
    _, stats = run_emit(installed, False, "1", n_mul=17, label_at=8)   # (the labelled one joins neither run)
    if stats.get("ff_regions") != 2 or stats.get("ff_ops") != 16:
        fail("a label on the 9th of 17 multiplies: %s regions of %s ops, not two of 8"
             % (stats.get("ff_regions"), stats.get("ff_ops")))
    want, _ = run_emit(KIT_EMIT, False, "1", n_mul=7)
    got, stats = run_emit(installed, False, "1", n_mul=7)
    if got != want or stats.get("ff_regions"):
        fail("7 multiplies (below A64_FASTFP_MIN) are not written as the kit writes them")
    _, stats = run_emit(installed, False, "1", n_mul=16, after_at=8)
    if stats.get("ff_regions") != 1 or stats.get("ff_ops") != 8:
        fail("a patch after the 9th of 16 multiplies: %s regions of %s ops, not one of 8 (the 7 after it too few)"
             % (stats.get("ff_regions"), stats.get("ff_ops")))
    os.environ.pop("A64_FASTFP", None)
    print("ok   the copy writes what the kit writes with A64_FASTFP=0; with it on, runs become regions, cut at labels and patches")


# ---- the start, head and text hooks, against the wrappers they replaced ----
HOOK = "{ extern int entry_sym_memcpy(Ctx *A64_NOESC); if (entry_sym_memcpy(c)) return; }   /* (nx2/entry_hooks.py) */"


def entry_below(L):
    """A function entered at 0x2000 with code below it at 0x1ff8 (a block it branches back to), a loop at its entry, and a
    host hook recorded for it; the instruction texts by word"""
    e = 0x2000
    body = {0x1ff8: (("op",), 0x91000421), 0x1ffc: (("ret",), 0xd65f03c0),
            0x2000: (("op",), 0x91000400), 0x2004: (("cbz", 0x2000, 1, 1, 1), 0xb5ffffe1),
            0x2008: (("b", 0x1ff8), 0x17fffffc)}
    texts = {0x91000421: ("c->x[1] = c->x[1] + 1;", 0), 0x91000400: ("c->x[0] = c->x[0] + 1;", 0)}
    L.funcs = {e: (body, {0x1ff8})}
    L.entries = {e}
    L.entry_hooks = {e: HOOK}
    return e, texts


def wrappers_wrote(L, e, texts):
    """What the replaced wrappers wrote: poll's pass over entry_hooks' over lift_fixes' over the kit's method"""
    import poll
    body, labels = L.funcs[e]
    text, refs = KIT_EMIT(L, e, texts) if (e in L.plt or min(body) == e) else (labels.add(e) or KIT_EMIT(L, e, texts))
    head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % e
    if not (e in L.plt or min(body) == e):
        at = text.index(head) + len(head)
        text = text[:at] + "goto L_%08x;\n" % e + text[at:]
    hook = (getattr(L, "entry_hooks", None) or {}).get(e)
    if hook is not None:
        at = text.index(head) + len(head)
        text = text[:at] + hook + "\n" + text[at:]
    text, _ = poll.add_polls(text)
    return text, refs


def check_hooks():
    import entry_hooks
    import lift_fixes
    import poll
    os.environ["A64_KEEP_FLAGS"] = "1"   # (no flag liveness over the made-up words)
    os.environ["A64_FASTFP"] = "0"
    lift_fixes.install()
    entry_hooks.install()
    poll.install()
    # (registered again, last to first: emit.add replaces each by its name, and the orders, not this, place them)
    again = (("text", "polls", poll.polls), ("head", "entry_goto", lift_fixes.entry_goto),
             ("head", "entry_call", entry_hooks.entry_call), ("start", "entry_label", lift_fixes.entry_label))
    try:
        for comments in (False, True):
            L = lifter(comments)
            e, texts = entry_below(L)
            want, _ = wrappers_wrote(L, e, texts)
            for registered in ("as installed", "again, last to first"):
                if registered != "as installed":
                    for point, name, fn in again:
                        emit.add(point, name, fn)
                L = lifter(comments)
                e, texts = entry_below(L)
                got, _ = a64_lift.Lifter.emit_function(L, e, texts)
                if got != want:
                    fail("hooks registered %s, comments %s, wrote\n%s\nthe wrappers they replaced\n%s"
                         % (registered, comments, got, want))
                if L.stats.get("entry_gotos") != 1 or L.stats.get("entry_hooks") != 1:
                    fail("the entry goto and the hook were not counted once each: %s" % dict(L.stats))
        lines = got.split("\n")
        head = lines.index("void f_%08x(Ctx *__restrict A64_NOESC c) {" % e)
        if lines[head + 1] != HOOK or lines[head + 2] != "goto L_%08x;" % e:
            fail("the hook's call and then the goto to the entry do not come first after the head:\n" + got)
        if got.count("A64_POLL(c);") != 2:
            fail("the two backward gotos have %d polls, not one each:\n%s" % (got.count("A64_POLL(c);"), got))
    finally:
        os.environ.pop("A64_KEEP_FLAGS", None)
        os.environ.pop("A64_FASTFP", None)
    try:
        emit.add("head", "no such hook", lambda lifter, e: None)
    except ValueError:
        pass
    else:
        fail("a head hook whose name is in no order was taken")
    print("ok   the hooks write what the wrappers they replaced wrote, registered in either order; HEAD_ORDER %s" %
          (emit.HEAD_ORDER,))


# ---- nx2/guest_locals.py's texts and localize hooks ----
def registers(L):
    """A function at 0x3000 that adds two registers, compares them (the flags) and returns; the instruction texts by word"""
    e = 0x3000
    body = {0x3000: (("op",), 0x8b040063), 0x3004: (("op",), 0xeb04007f), 0x3008: (("ret",), 0xd65f03c0)}
    texts = {0x8b040063: ("c->x[3] = c->x[3] + c->x[4];", 0),
             0xeb04007f: ("{ uint64_t _r = c->x[3] - c->x[4]; c->n = (int64_t)_r < 0; c->z = _r == 0; }", 0)}
    L.funcs = {e: (body, set())}
    L.entries = {e}
    return e, texts


TOUCHED = [False]   # (what the made-up patch question answers: check_locals sets it)


def check_locals():
    import guest_locals
    os.environ["A64_KEEP_FLAGS"] = "1"
    os.environ["A64_FASTFP"] = "0"
    guest_locals.install(lambda text: TOUCHED[0] and "c->x[4]" in text)
    guest_locals.install_plain()
    try:
        L = lifter(False)
        e, texts = registers(L)
        want, _ = KIT_EMIT(L, e, texts)   # (the kit's method asks a64_lift's local_regs, the default guest_locals set there)
        got, _ = a64_lift.Lifter.emit_function(L, e, texts)
        if got != want:
            fail("guest locals installed: emit wrote\n%s\nthe kit's method with the same defaults\n%s" % (got, want))
        if "uint64_t x3_ = c->x[3]" not in got or "uint8_t fn_ = c->n" not in got:
            fail("guest locals installed, the function has no register or flag locals (emit did not ask a64_lift's "
                 "local_regs when it wrote it):\n" + got)
        L = lifter(False)
        e, texts = registers(L)
        L.no_local.add(e)
        got, _ = a64_lift.Lifter.emit_function(L, e, texts)
        if "x3_" in got or "fn_" in got or "c->x[3] = c->x[3] + c->x[4];" not in got:
            fail("a function in no_local got locals (registers or flags):\n" + got)
        TOUCHED[0] = True
        L = lifter(False)
        e, texts = registers(L)
        got, _ = a64_lift.Lifter.emit_function(L, e, texts)
        if "x3_" in got or "fn_" in got or L.stats.get("locals_kept_for_patches") != 1:
            fail("a function the patches would change got locals, or was not counted once (%s):\n%s"
                 % (dict(L.stats), got))
        TOUCHED[0] = False
        seen = []
        hook = emit._localize[0]
        emit.set_localize(lambda lifter, e, text, local, dirty: seen.append((lifter, e)) or hook(lifter, e, text, local, dirty))
        try:
            L = lifter(False)
            e, texts = registers(L)
            a64_lift.Lifter.emit_function(L, e, texts)
        finally:
            emit.set_localize(hook)
        if seen != [(L, e)]:
            fail("the localize hook was not told the function being written once: %s" % seen)
        names = emit.fingerprint()
        if ("guest_locals", "install.<locals>.localize") not in names or \
                ("guest_locals", "install_plain.<locals>.plain") not in names:
            fail("emit.fingerprint() leaves out guest_locals' hooks (the new processes would not compare them): %s" % names)
    finally:
        os.environ.pop("A64_KEEP_FLAGS", None)
        os.environ.pop("A64_FASTFP", None)
        TOUCHED[0] = False
    print("ok   guest locals as hooks: the kit's defaults asked when a function is written; no_local and patched functions "
          "keep the context; the localize hook told its function")


def main():
    check_text()
    check_tree()
    check_run()
    check_hooks()
    check_locals()
    print("lift emit: ok")


if __name__ == "__main__":
    main()
