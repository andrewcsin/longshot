"""(longshot) Scalar float min/max on a native compare where that is exact: FMIN/FMAX/FMINNM/FMAXNM. The kit's
translator (suyu's arm64_to_c.h: EmitFPMinMax) writes them as integer code on the raw bits, which orders every input
exactly, NaNs and FPCR.FZ included: ~20 instructions and several unpredictable branches. With FPCR.FZ off, neither
input a NaN and not both zero, the IEEE compare orders exactly as that code does (subnormals ordered, equal non-zero
values have equal bits), sets no FPSR bit, and FPCR.DN only acts on NaN results: so those inputs take the native
compare, and everything else runs the kit's code as before, which stays in the text as the else branch. (Scalar FCMP
has the kit's own native path, a64_fcmp32 / a64_fcmp32k, and is left to it.)

The kit's files are not edited (third_party/: CONTRIBUTING.md). install(), called from nx2/lift.py after insn's, wraps
a64emit.translate and rewrites the shape in the text it returns, before a64_lift.op_text sees it. A shape the pattern
below no longer matches is left as the kit wrote it: the count install() prints at the end of a lift says how many
were rewritten.

On by default; A64_FAST_FPCMP=0 at lift time lifts without it (the lift key holds the switch)."""
import os
import re

import a64emit

_NUM = r"0x[0-9a-f]+ULL"
# EmitFPMinMax: the operands, the constants, the exact choice of _v, then `store`, which consumes _v
MINMAX = re.compile(
    r"(\{ uint64_t _a=[^;]*?,_b=[^;]*?,_v; const uint64_t _sign=(" + _NUM + "),_exp=" + _NUM + ",_frac=" + _NUM +
    ",_quiet=" + _NUM + r";\n    )"
    r"(if\(c->fpcr & \(1ULL<<24\)\) \{.*?"
    r"if\(\(c->fpcr&\(1ULL<<25\)\)&&\(\(_v&_exp\)==_exp\)&&\(_v&_frac\)\) \{ _v=_exp\|_quiet; \} )(.*?)( \} \})", re.S)

stats = {"minmax": 0}


def _operands(dbl):
    """_fa, _fb: the raw bits _a, _b as floats"""
    t, sz = ("double", "8") if dbl else ("float", "4")
    return "%s _fa,_fb; memcpy(&_fa,&_a,%s); memcpy(&_fb,&_b,%s);" % (t, sz, sz)


def _minmax(m):
    head, sign, exact, store, close = m.groups()
    minimum = "(_less?_a:_b)" in exact
    if not minimum and "(_less?_b:_a)" not in exact:
        return m.group(0)   # (not the shape this was written for: left as it is)
    stats["minmax"] += 1
    return (head + _operands(sign == "0x8000000000000000ULL") +
            " if(__builtin_expect(!(c->fpcr&(1ULL<<24))&&!__builtin_isunordered(_fa,_fb)&&((_a|_b)&~_sign),1)) { _v=(_fa<_fb)?" +
            ("_a:_b" if minimum else "_b:_a") + "; " + store + " } else {\n    " + exact + store + close + " }")


def fast(text):
    """one instruction's C from the translator, with its FCMP or FMIN/FMAX given the native fast path"""
    if "_quiet=" not in text:
        return text
    return MINMAX.sub(_minmax, text)


def on():
    """on unless A64_FAST_FPCMP=0"""
    return os.environ.get("A64_FAST_FPCMP", "1")[:1] != "0"


_installed = False


def install():
    """a64emit.translate wrapped: its texts through fast(). Once; nothing is wrapped while the switch is off"""
    global _installed
    if _installed:
        return
    _installed = True
    if not on():
        return
    base_translate = a64emit.translate

    def translate(items, batch=65536):
        tx, fl = base_translate(items, batch)
        out = []
        for t in tx:
            f = fast(t)
            if f != t:   # (the plain text stays with it, for the functions a game patch finds its place in: install_emit)
                f = _Fast(f)
                f.plain = t
            out.append(f)
        return out, fl

    a64emit.translate = translate


class _Fast(str):
    """an instruction's C with the fast path; .plain: the same instruction as the translator gave it"""
    plain = None


class _Plain:
    """a function's view of the instructions' texts with every fast path taken back (emit_function reads texts[key] only)"""

    def __init__(self, texts):
        self.texts = texts

    def __getitem__(self, key):
        text, flags = self.texts[key]
        return (text.plain if isinstance(text, _Fast) else text), flags


def install_emit():
    """op_text and emit_function wrapped, after fastvec's and locals' (lift.py): a function that keeps its registers in the
    context because a game patch names it (Lifter.no_local: nx2/oot_patches.py's addresses, the spliced and hooked ones) is
    written with the translator's own compares too. A patch finds its place by the lifted text: upstream's horse jump and
    moving floor patches look for `a64_fcmp32(c,...)` and found a fast compare instead (0 places, 2026-11-18)"""
    if not on():
        return
    import a64_lift
    base_op_text = a64_lift.op_text
    base_emit = a64_lift.Lifter.emit_function

    def op_text(t, fpx):
        r = base_op_text(t, fpx)
        # (the same instruction as a function that keeps the context is written: the translator's own compare, and the kit's
        # passes with the flags in the context. The kit writes a scalar compare as `{ if (!a64_fcmp32(c,a,b)) ... }` there
        # and as `_fk = a64_fcmp32k(...)` with local flags, once for the whole lift, whatever function the text ends up in)
        keep = a64_lift.local_flags
        a64_lift.local_flags = lambda: False
        try:
            plain = base_op_text(t.plain if isinstance(t, _Fast) else t, fpx)
        finally:
            a64_lift.local_flags = keep
        if plain != r:
            r = _Fast(r)
            r.plain = plain
        return r

    def emit_function(self, e, texts):
        return base_emit(self, e, _Plain(texts) if e in self.no_local else texts)
    a64_lift.op_text = op_text
    a64_lift.Lifter.emit_function = emit_function
